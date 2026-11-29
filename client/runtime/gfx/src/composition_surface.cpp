// Provenance: reference A native/src/gfx/composition_surface.cpp (SHA-256 7303455dfe0adb5e43065db27845c41b7af068be3f0aa1d9a7e95f12b9d0e127),
// adapted (S02): include paths and instance-owned diagnostics; swap chain, DirectComposition and buffer
// management unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/gfx/composition_surface.h"

#include <algorithm>

#include "motchi/core/log.h"

namespace motchi::gfx {

namespace {
constexpr UINT kMinSize = 8;

void report(log::Log* log, std::string_view what, HRESULT hr, UINT w = 0, UINT h = 0) {
    if (!log) return;
    log::Context c;
    c.text(what);
    if (w || h) c.text(" ").number(w).text("x").number(h);
    c.text(" hr=").hex(static_cast<uint32_t>(hr));
    log->warn(MOTCHI_RT_STAGE_FRAME, MOTCHI_RT_E_DEVICE_UNAVAILABLE, c.view());
}
}  // namespace

bool CompositionSurface::create(GpuDevice& gpu, HWND hwnd, UINT width, UINT height) {
    destroy();
    device_ = gpu.device();
    capacityW_ = contentW_ = std::max(width, kMinSize);
    capacityH_ = contentH_ = std::max(height, kMinSize);

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = capacityW_;
    desc.Height = capacityH_;
    desc.Format = kFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kBufferCount;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    ComPtr<IDXGISwapChain1> sc1;
    HRESULT hr = gpu.factory()->CreateSwapChainForComposition(gpu.queue(), &desc, nullptr, &sc1);
    if (FAILED(hr) || FAILED(sc1.As(&swapChain_))) {
        report(log_, "CreateSwapChainForComposition failed", hr, capacityW_, capacityH_);
        destroy();
        return false;
    }
    swapChain_->SetMaximumFrameLatency(1);
    waitable_ = swapChain_->GetFrameLatencyWaitableObject();

    // A DComp device without a rendering device is enough to host swap chains.
    hr = DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&dcomp_));
    if (SUCCEEDED(hr)) hr = dcomp_->CreateTargetForHwnd(hwnd, TRUE, &target_);
    if (SUCCEEDED(hr)) hr = dcomp_->CreateVisual(&visual_);
    if (SUCCEEDED(hr)) hr = visual_->SetContent(swapChain_.Get());
    if (SUCCEEDED(hr)) hr = target_->SetRoot(visual_.Get());
    if (SUCCEEDED(hr)) hr = dcomp_->Commit();
    if (FAILED(hr)) {
        report(log_, "DirectComposition setup failed", hr);
        destroy();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = kBufferCount;
    if (FAILED(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap_)))) {
        destroy();
        return false;
    }
    rtvStride_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    if (!acquireBuffers()) {
        destroy();
        return false;
    }
    return true;
}

void CompositionSurface::destroy() {
    releaseBuffers();
    rtvHeap_.Reset();
    if (visual_) visual_->SetContent(nullptr);
    if (target_) target_->SetRoot(nullptr);
    visual_.Reset();
    target_.Reset();
    if (dcomp_) dcomp_->Commit();
    dcomp_.Reset();
    if (waitable_) {
        CloseHandle(waitable_);
        waitable_ = nullptr;
    }
    swapChain_.Reset();
    device_ = nullptr;
    capacityW_ = capacityH_ = contentW_ = contentH_ = 0;
}

bool CompositionSurface::acquireBuffers() {
    for (UINT i = 0; i < kBufferCount; ++i) {
        if (FAILED(swapChain_->GetBuffer(i, IID_PPV_ARGS(&buffers_[i])))) return false;
        device_->CreateRenderTargetView(buffers_[i].Get(), nullptr, rtv(i));
    }
    return true;
}

void CompositionSurface::releaseBuffers() {
    for (auto& b : buffers_) b.Reset();
}

bool CompositionSurface::resizeBuffers(UINT width, UINT height) {
    if (!swapChain_) return false;
    width = std::max(width, kMinSize);
    height = std::max(height, kMinSize);
    if (width == capacityW_ && height == capacityH_) return setContentSize(width, height);
    releaseBuffers();
    const HRESULT hr = swapChain_->ResizeBuffers(kBufferCount, width, height, kFormat,
                                                 DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    if (FAILED(hr) || !acquireBuffers()) {
        // Never leave a swap chain without buffers behind: the next frame would dereference null.
        report(log_, "ResizeBuffers failed", hr, width, height);
        destroy();
        return false;
    }
    capacityW_ = contentW_ = width;
    capacityH_ = contentH_ = height;
    // ResizeBuffers resets the source size; reset the compensating transform with it.
    DXGI_MATRIX_3X2_F identity{};
    identity._11 = identity._22 = 1.0f;
    swapChain_->SetMatrixTransform(&identity);
    return true;
}

bool CompositionSurface::setContentSize(UINT width, UINT height) {
    if (!swapChain_) return false;
    width = std::clamp(width, kMinSize, capacityW_);
    height = std::clamp(height, kMinSize, capacityH_);
    if (width == contentW_ && height == contentH_) return true;
    HRESULT hr = swapChain_->SetSourceSize(width, height);
    if (FAILED(hr)) {
        report(log_, "SetSourceSize failed", hr, width, height);
        return false;
    }
    // A composition swap chain stretches its source region to the buffer size
    // (DXGI_SCALING_STRETCH is mandatory). The inverse scale keeps the content 1:1.
    DXGI_MATRIX_3X2_F m{};
    m._11 = static_cast<float>(width) / static_cast<float>(capacityW_);
    m._22 = static_cast<float>(height) / static_cast<float>(capacityH_);
    hr = swapChain_->SetMatrixTransform(&m);
    if (FAILED(hr)) {
        report(log_, "SetMatrixTransform failed", hr);
        swapChain_->SetSourceSize(contentW_, contentH_);
        return false;
    }
    contentW_ = width;
    contentH_ = height;
    return true;
}

D3D12_CPU_DESCRIPTOR_HANDLE CompositionSurface::rtv(UINT i) const {
    D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap_->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(i) * rtvStride_;
    return h;
}

HRESULT CompositionSurface::present() { return swapChain_ ? swapChain_->Present(1, 0) : E_POINTER; }

}  // namespace motchi::gfx
