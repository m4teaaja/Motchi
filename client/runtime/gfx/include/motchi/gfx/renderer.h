// Provenance: reference A native/src/gfx/renderer.h (SHA-256 7152408194030466e2f6c255ae82da49387cf47db7968ad5afb6409b5f36c5b6),
// adapted (S02): include paths, instance-owned diagnostics, upload/growth counters for evidence. Frame
// resources, fence gating and the single instanced batch are unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <array>
#include <cstdint>

#include "motchi/core/geometry.h"
#include "motchi/gfx/composition_surface.h"
#include "motchi/gfx/gpu_device.h"
#include "motchi/gfx/gpu_types.h"

namespace motchi::gfx {

// CPU copy of the glyph atlas plus the row range that changed since the last upload.
struct AtlasSource {
    const uint8_t* pixels = nullptr;
    uint32_t size = 0;      // square, R8
    uint32_t dirtyTop = 0;  // [dirtyTop, dirtyBottom) rows need uploading
    uint32_t dirtyBottom = 0;
};

struct FrameTimings {
    uint32_t drawCalls = 0;
    uint32_t instances = 0;
    double gpuMs = 0;  // measured with timestamp queries, reported ~2 frames late
};

// Monotonic renderer counters (evidence; owned by the render thread).
struct RendererStats {
    uint64_t frames = 0;           // endFrame submissions
    uint64_t atlasUploads = 0;     // frames that copied glyph rows
    uint64_t atlasRowsUploaded = 0;
    uint64_t fullAtlasUploads = 0; // uploads of the whole atlas (create, reset, failed frame)
    uint64_t instanceGrowths = 0;  // instance buffer reallocations
    uint64_t growthFailures = 0;   // a buffer could not grow (out of memory)
};

// Batched instanced renderer. One root signature, one cached PSO, persistent mapped upload
// buffers per frame in flight; nothing is created per frame unless a buffer has to grow.
//
// Frame resources (command allocator, instance buffer, atlas staging) are touched only after
// the fence of the frame that last used them has *confirmed* completion; otherwise beginFrame
// reports Busy and the caller retries later.
class Renderer {
public:
    static constexpr uint32_t kFramesInFlight = 2;
    static constexpr size_t kMaxInstances = size_t{1} << 18;  // 16 MiB of instance data per frame
    enum class Status {
        Ok,
        Busy,         // the previous use of this frame's resources has not finished: retry later
        DeviceLost,   // device removed/reset: recreate everything
        SurfaceLost,  // presentation failed: recreate the swap chain
        OutOfMemory,  // a buffer could not grow
        Error,        // other API failure
    };
    static const char* toString(Status s);

    Renderer() = default;
    ~Renderer() { destroy(); }
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool create(GpuDevice& gpu, uint32_t atlasSize);
    // The caller must have confirmed that no GPU work referencing these resources is pending.
    void destroy();

    // Optional diagnostic sink (not owned).
    void setLog(log::Log* log) { log_ = log; }

    // Waits (at most `waitMs`, cancellable) for this frame slot's previous GPU work.
    Status beginFrame(GpuDevice& gpu, DWORD waitMs, HANDLE cancel);
    // Write-only (write-combined) memory for `count` instances of the current frame; nullptr if
    // the buffer cannot grow. At most kMaxInstances are accepted.
    GpuInstance* mapInstances(size_t count);
    // Records, submits and presents. `atlasUploaded` becomes true only when the dirty glyph rows
    // were actually submitted to the GPU.
    Status endFrame(GpuDevice& gpu, CompositionSurface& surface, size_t count, Vec2 origin, const AtlasSource& atlas,
                    float textGamma, bool& atlasUploaded);

    [[nodiscard]] const FrameTimings& timings() const { return timings_; }
    [[nodiscard]] const RendererStats& stats() const { return stats_; }
    [[nodiscard]] bool valid() const { return device_ != nullptr; }
    // Video memory owned by the renderer (atlas, staging, instance and readback buffers).
    [[nodiscard]] uint64_t allocatedBytes() const;
    // Marks the whole atlas for re-upload (after a failed frame, the GPU copy may be incomplete).
    void invalidateAtlas() { atlasNeedsFullUpload_ = true; }

private:
    struct Frame {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12Resource> instances;
        GpuInstance* instanceMap = nullptr;
        size_t instanceCapacity = 0;
        ComPtr<ID3D12Resource> atlasStaging;
        uint8_t* atlasStagingMap = nullptr;
        uint64_t fence = 0;
        bool timestampsPending = false;
    };

    bool createPipeline();
    bool ensureInstanceCapacity(Frame& f, size_t count);

    ID3D12Device* device_ = nullptr;
    log::Log* log_ = nullptr;
    ComPtr<ID3D12RootSignature> rootSignature_;
    ComPtr<ID3D12PipelineState> pso_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<ID3D12DescriptorHeap> srvHeap_;
    ComPtr<ID3D12Resource> atlas_;
    D3D12_RESOURCE_STATES atlasState_ = D3D12_RESOURCE_STATE_COPY_DEST;
    bool atlasNeedsFullUpload_ = true;
    uint32_t atlasSize_ = 0;
    uint32_t atlasRowPitch_ = 0;
    ComPtr<ID3D12QueryHeap> queryHeap_;
    ComPtr<ID3D12Resource> queryReadback_;
    uint64_t timestampFrequency_ = 0;
    std::array<Frame, kFramesInFlight> frames_;
    uint32_t frameIndex_ = 0;
    bool frameBegun_ = false;
    FrameTimings timings_;
    RendererStats stats_;
};

}  // namespace motchi::gfx
