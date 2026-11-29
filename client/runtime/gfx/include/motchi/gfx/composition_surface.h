// Provenance: reference A native/src/gfx/composition_surface.h (SHA-256 eb6c9090934a421dedca54015de636f35c3ec16213d93b4dbb8e468e712dc56a),
// adapted (S02): include paths, instance-owned diagnostics. Behavior unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <dcomp.h>

#include <array>

#include "motchi/gfx/gpu_device.h"

namespace motchi::gfx {

// Premultiplied-alpha swap chain presented through DirectComposition onto a
// WS_EX_NOREDIRECTIONBITMAP window, giving per-pixel transparency without GDI.
//
// The buffers have a *capacity*; the visible *content* is a top-left sub-rectangle selected with
// IDXGISwapChain2::SetSourceSize. Switching between the full-screen GUI and the small HUD region
// therefore costs no reallocation and no GPU synchronisation; buffers only grow, and shrink when
// the owner releases the surface after a period of inactivity.
//
// No display affinity is ever set: the overlay keeps normal capture visibility.
class CompositionSurface {
public:
    static constexpr UINT kBufferCount = 2;
    static constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_B8G8R8A8_UNORM;

    CompositionSurface() = default;
    ~CompositionSurface() { destroy(); }
    CompositionSurface(const CompositionSurface&) = delete;
    CompositionSurface& operator=(const CompositionSurface&) = delete;

    bool create(GpuDevice& gpu, HWND hwnd, UINT width, UINT height);
    // The caller must have confirmed that the GPU no longer uses the back buffers.
    void destroy();

    // Optional diagnostic sink (not owned).
    void setLog(log::Log* log) { log_ = log; }

    // True when `width` x `height` fits into the current buffers.
    [[nodiscard]] bool fits(UINT width, UINT height) const { return width <= capacityW_ && height <= capacityH_; }
    // Reallocates the buffers (GPU must be idle). On failure the surface is destroyed.
    bool resizeBuffers(UINT width, UINT height);
    // Selects the visible region inside the buffers (no reallocation).
    bool setContentSize(UINT width, UINT height);

    [[nodiscard]] bool valid() const { return swapChain_ != nullptr; }
    [[nodiscard]] UINT width() const { return contentW_; }  // visible content
    [[nodiscard]] UINT height() const { return contentH_; }
    [[nodiscard]] UINT capacityWidth() const { return capacityW_; }
    [[nodiscard]] UINT capacityHeight() const { return capacityH_; }
    [[nodiscard]] UINT currentIndex() const { return swapChain_->GetCurrentBackBufferIndex(); }
    [[nodiscard]] ID3D12Resource* backBuffer(UINT i) const { return buffers_[i].Get(); }
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE rtv(UINT i) const;
    [[nodiscard]] HANDLE frameLatencyWaitable() const { return waitable_; }
    // Video memory held by the back buffers (estimate: width x height x 4 bytes x buffers).
    [[nodiscard]] uint64_t bufferBytes() const {
        return static_cast<uint64_t>(capacityW_) * capacityH_ * 4u * kBufferCount;
    }

    HRESULT present();

private:
    bool acquireBuffers();
    void releaseBuffers();

    ID3D12Device* device_ = nullptr;
    log::Log* log_ = nullptr;
    ComPtr<IDXGISwapChain3> swapChain_;
    ComPtr<IDCompositionDevice> dcomp_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<ID3D12DescriptorHeap> rtvHeap_;
    UINT rtvStride_ = 0;
    std::array<ComPtr<ID3D12Resource>, kBufferCount> buffers_;
    HANDLE waitable_ = nullptr;  // owned by the swap chain's lifetime; closed in destroy()
    UINT capacityW_ = 0, capacityH_ = 0;
    UINT contentW_ = 0, contentH_ = 0;
};

}  // namespace motchi::gfx
