// Direct use of the gfx stack (device, composition surface, renderer, text) on the test thread, for the
// renderer and visual-capture tests: a composition window, one-call frames and a back-buffer readback.
// Test-only; independently authored.
#pragma once
#include <d3d12.h>

#include <cstring>
#include <vector>

#include "gfx_harness.h"
#include "motchi/gfx/composition_surface.h"
#include "motchi/gfx/draw_list.h"
#include "motchi/gfx/renderer.h"
#include "motchi/gfx/text_system.h"

namespace motchi::gfxtest {

class CompositionWindow {
public:
    CompositionWindow(int w, int h) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"MotchiS02TestComposition";
        RegisterClassExW(&wc);
        hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName,
                                L"Motchi S02 composition fixture", WS_POPUP, 40, 40, w, h, nullptr, nullptr,
                                wc.hInstance, nullptr);
        if (hwnd_) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
    ~CompositionWindow() {
        if (hwnd_) DestroyWindow(hwnd_);
    }
    CompositionWindow(const CompositionWindow&) = delete;
    CompositionWindow& operator=(const CompositionWindow&) = delete;
    [[nodiscard]] HWND hwnd() const { return hwnd_; }
    static void pump() {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    }

private:
    HWND hwnd_ = nullptr;
};

struct DirectStack {
    gfx::GpuDevice device;
    gfx::CompositionSurface surface;
    gfx::Renderer renderer;
    gfx::TextSystem text;

    bool create(HWND hwnd, UINT w, UINT h) {
        return device.create(false, hwnd, args().adapter) && surface.create(device, hwnd, w, h) &&
               renderer.create(device, gfx::TextSystem::kAtlasSize) && text.create();
    }
    // Renders `lists` (with opacities) in one batch, paced by DXGI by default. Fault/backpressure probes can
    // supply a signaled test event to bypass compositor admission and target renderer fences.
    // A caller can supply a waitable override for deterministic timeout coverage. The separate 1 s default
    // accommodates the WARP lane's 250 ms GPU timing bound. A timeout is backpressure: do not enter beginFrame,
    // which would turn a missed display deadline into a blocking GPU-fence wait.
    gfx::Renderer::Status frame(const std::vector<std::pair<const gfx::DrawList*, float>>& lists, UINT* renderedIndex = nullptr,
                                DWORD waitMs = 100, HANDLE latencyWaitableOverride = nullptr,
                                DWORD latencyTimeoutMs = 1000) {
        const HANDLE latencyWaitable = latencyWaitableOverride ? latencyWaitableOverride : surface.frameLatencyWaitable();
        if (!latencyWaitable) return gfx::Renderer::Status::Error;
        const DWORD wait = WaitForSingleObject(latencyWaitable, latencyTimeoutMs);
        if (wait == WAIT_TIMEOUT) return gfx::Renderer::Status::Busy;
        if (wait != WAIT_OBJECT_0) return gfx::Renderer::Status::Error;
        CompositionWindow::pump();
        gfx::Renderer::Status s = renderer.beginFrame(device, waitMs, nullptr);
        if (s != gfx::Renderer::Status::Ok) return s;
        size_t total = 0;
        for (const auto& l : lists) total += l.first->size();
        gfx::GpuInstance* dst = renderer.mapInstances(total);
        if (!dst) return gfx::Renderer::Status::OutOfMemory;
        size_t written = 0;
        for (const auto& l : lists) {
            l.first->emitTo(dst + written, Vec2{}, l.second);
            written += l.first->size();
        }
        if (renderedIndex) *renderedIndex = surface.currentIndex();
        bool uploaded = false;
        s = renderer.endFrame(device, surface, written, Vec2{}, text.atlas(), 0.82f, uploaded);
        if (uploaded) text.markAtlasUploaded();
        return s;
    }
    bool frameOrRelease(const std::vector<std::pair<const gfx::DrawList*, float>>& lists,
                        UINT* renderedIndex = nullptr, DWORD waitMs = 100) {
        const gfx::Renderer::Status status = frame(lists, renderedIndex, waitMs);
        if (status == gfx::Renderer::Status::Ok) return true;
        CHECK(status == gfx::Renderer::Status::Ok);
        CHECK(release());
        return false;
    }
    // Copies back buffer `index` (BGRA8, premultiplied) into `pixels` (width * height * 4 bytes).
    bool readback(UINT index, std::vector<uint8_t>& pixels, UINT& width, UINT& height) {
        ID3D12Resource* buffer = surface.backBuffer(index);
        if (!buffer) return false;
        const D3D12_RESOURCE_DESC desc = buffer->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT64 total = 0;
        device.device()->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, &total);
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = total;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> rb;
        ComPtr<ID3D12CommandAllocator> alloc;
        ComPtr<ID3D12GraphicsCommandList> list;
        if (FAILED(device.device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                                            nullptr, IID_PPV_ARGS(&rb))) ||
            FAILED(device.device()->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
            FAILED(device.device()->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr,
                                                      IID_PPV_ARGS(&list))))
            return false;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = buffer;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
        dst.pResource = rb.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = fp;
        src.pResource = buffer;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        list->ResourceBarrier(1, &b);
        if (FAILED(list->Close())) return false;
        ID3D12CommandList* lists[] = {list.Get()};
        device.queue()->ExecuteCommandLists(1, lists);
        if (device.waitIdle(5000) != gfx::WaitResult::Completed) return false;
        width = surface.width();
        height = surface.height();
        pixels.assign(static_cast<size_t>(width) * height * 4, 0);
        uint8_t* mapped = nullptr;
        const D3D12_RANGE all{0, static_cast<SIZE_T>(total)};
        if (FAILED(rb->Map(0, &all, reinterpret_cast<void**>(&mapped)))) return false;
        for (UINT y = 0; y < height; ++y)
            std::memcpy(pixels.data() + static_cast<size_t>(y) * width * 4, mapped + fp.Offset + static_cast<size_t>(y) * fp.Footprint.RowPitch,
                        static_cast<size_t>(width) * 4);
        const D3D12_RANGE none{0, 0};
        rb->Unmap(0, &none);
        return true;
    }
    // Ordered release: GPU idle (or removed) first, then renderer, surface, device.
    bool release() {
        const gfx::WaitResult w = device.lost() ? gfx::WaitResult::DeviceRemoved : device.waitIdle(5000);
        if (w != gfx::WaitResult::Completed && w != gfx::WaitResult::DeviceRemoved) return false;
        // Same rule as the overlay (OverlayOptions::removedDeviceRetireMs): a removed device's completed fence does
        // not prove its earlier work stopped, so its objects are kept for the grace period first.
        if (w == gfx::WaitResult::DeviceRemoved) Sleep(1000);
        renderer.destroy();
        surface.destroy();
        device.destroy();
        return true;
    }
};

}  // namespace motchi::gfxtest
