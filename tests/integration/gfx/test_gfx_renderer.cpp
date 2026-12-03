// GFX-01 renderer qualification on controlled fixed geometry: adapter on the target monitor, one batch,
// timestamp bounds, no waits and no allocations after warmup, dirty atlas upload, busy frame slots under a
// real GPU stall, buffer resize after an idle wait, and real device removal. Hardware adapter or WARP.
// Independently authored.
#include <cstdio>
#include <vector>

#include "../../unit/gfx/alloc_counter.h"
#include "direct_render.h"

using namespace motchi;
using namespace motchi::gfxtest;
using Status = gfx::Renderer::Status;

namespace {
gfx::DrawList fixedScene(gfx::TextSystem& text) {
    gfx::DrawList dl;
    for (int i = 0; i < 96; ++i)
        dl.rect(RectF{float(4 + (i % 12) * 24), float(4 + (i / 12) * 14), 20, 10}, Color::rgb(0x8B5CF6, 0xC0), 3);
    dl.gradient(RectF{4, 120, 280, 20}, Color::rgb(0x000000), Color::rgb(0xFFFFFF), false, 4);
    dl.shadow(RectF{20, 150, 100, 30}, Color::rgb(0, 160), 6, 6);
    text.draw(dl, gfx::Font::Regular, 16, 140, 172, "Motchi 144 FPS", Color::rgb(0xFFFFFF));
    return dl;
}
}  // namespace

TEST_CASE("adapter-on-target-monitor") {
    requireAdapter();
    CompositionWindow win(320, 200);
    gfx::GpuDevice d;
    REQUIRE(d.create(false, win.hwnd(), args().adapter));
    std::printf("adapter: %ls (software=%d, drives window monitor=%d)\n", d.adapterDescription(), d.adapterIsSoftware() ? 1 : 0,
                d.adapterDrivesWindowMonitor() ? 1 : 0);
    if (args().adapter == gfx::AdapterPolicy::Hardware) {
        CHECK(!d.adapterIsSoftware());
        CHECK(d.adapterDrivesWindowMonitor());  // A: render where DWM composes, no cross-adapter copy
    } else {
        CHECK(d.adapterIsSoftware());
    }
    CHECK(d.waitIdle(1000) == gfx::WaitResult::Completed);  // nothing submitted yet: trivially complete
}

TEST_CASE("frame-latency-timeout-does-not-submit") {
    requireAdapter();
    CompositionWindow win(320, 200);
    DirectStack s;
    REQUIRE(s.create(win.hwnd(), 320, 200));
    gfx::DrawList scene = fixedScene(s.text);
    const std::vector<std::pair<const gfx::DrawList*, float>> lists{{&scene, 1.0f}};
    HANDLE unsignaled = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    REQUIRE(unsignaled != nullptr);

    const gfx::GpuDeviceStats d0 = s.device.stats();
    const gfx::RendererStats r0 = s.renderer.stats();
    CHECK(s.frame(lists, nullptr, 100, unsignaled, 0) == Status::Busy);
    CloseHandle(unsignaled);

    const gfx::GpuDeviceStats d1 = s.device.stats();
    const gfx::RendererStats r1 = s.renderer.stats();
    CHECK(d1.signals == d0.signals);             // no command queue/fence submission
    CHECK(d1.waits == d0.waits);                 // beginFrame was never entered
    CHECK(d1.blockingWaits == d0.blockingWaits); // frame-latency timeout did not become a GPU fence wait
    CHECK(r1.frames == r0.frames);               // no rendered frame was submitted
    CHECK(s.release());
}

TEST_CASE("one-batch-timestamps-no-waits-no-allocations") {
    requireAdapter();
    CompositionWindow win(320, 200);
    DirectStack s;
    REQUIRE(s.create(win.hwnd(), 320, 200));
    gfx::DrawList scene = fixedScene(s.text);
    const std::vector<std::pair<const gfx::DrawList*, float>> lists{{&scene, 1.0f}};
    auto renderRequired = [&]() {
        const Status status = s.frame(lists, nullptr, 100, nullptr, 1000, true);
        if (status == Status::Ok) return true;
        CHECK(status == Status::Ok);
        return false;
    };
    // Busy is a failed sample, but still retire the GPU stack in order before returning.
    if (!renderRequired()) {
        CHECK(s.release());
        return;
    }
    CHECK(s.renderer.stats().fullAtlasUploads == 1);  // first frame uploads the whole atlas
    for (int i = 0; i < 20; ++i) {  // warmup
        if (!renderRequired()) {
            CHECK(s.release());
            return;
        }
    }
    const gfx::GpuDeviceStats d0 = s.device.stats();
    const gfx::RendererStats r0 = s.renderer.stats();
    const unsigned long long a0 = allocations();
    double gpuMin = 1e9, gpuMax = 0;
    bool measuredFramesCompleted = true;
    for (int i = 0; i < 120; ++i) {
        if (!renderRequired()) {
            measuredFramesCompleted = false;
            break;
        }
        CHECK(s.renderer.timings().drawCalls == 1);
        CHECK(s.renderer.timings().instances == scene.size());
        gpuMin = std::min(gpuMin, s.renderer.timings().gpuMs);
        gpuMax = std::max(gpuMax, s.renderer.timings().gpuMs);
    }
    if (!measuredFramesCompleted) {
        CHECK(s.release());
        return;
    }
    const unsigned long long a1 = allocations();
    const gfx::GpuDeviceStats d1 = s.device.stats();
    const gfx::RendererStats r1 = s.renderer.stats();
    CHECK(a1 == a0);                                    // no C++ heap allocation per frame after warmup
    const uint64_t blockingWaits = d1.blockingWaits - d0.blockingWaits;
    CHECK(blockingWaits == 0); // after warmup and successful frame-latency pacing, both adapter lanes are no-wait
    CHECK(d1.timeouts == d0.timeouts);
    CHECK(r1.atlasUploads == r0.atlasUploads);          // no new glyphs: no atlas traffic
    CHECK(r1.instanceGrowths == r0.instanceGrowths);    // no buffer growth
    CHECK(r1.frames - r0.frames == 120);
    const double bound = args().adapter == gfx::AdapterPolicy::Warp ? 250.0 : 5.0;
    CHECK(gpuMin > 0.0);
    CHECK(gpuMax < bound);
    std::printf("120 frames: %zu instances, 1 draw call each; GPU %.4f..%.4f ms; blocking waits %llu; allocations %llu\n",
                scene.size(), gpuMin, gpuMax, (unsigned long long)blockingWaits, a1 - a0);
    char rec[256];
    std::snprintf(rec, sizeof rec,
                  "adapter=%s instances=%zu drawCallsPerFrame=1 frames=120 gpuMsMin=%.4f gpuMsMax=%.4f blockingWaits=%llu "
                  "allocations=%llu atlasUploads=%llu\n",
                  args().adapterName.c_str(), scene.size(), gpuMin, gpuMax,
                  (unsigned long long)blockingWaits, a1 - a0,
                  (unsigned long long)(r1.atlasUploads - r0.atlasUploads));
    writeText("gfx-fixed-geometry-" + args().adapterName + ".txt", rec);
    CHECK(s.release());
}

TEST_CASE("dirty-atlas-rows") {
    requireAdapter();
    CompositionWindow win(320, 200);
    DirectStack s;
    REQUIRE(s.create(win.hwnd(), 320, 200));
    gfx::DrawList dl;
    s.text.draw(dl, gfx::Font::Regular, 14, 4, 20, "abc", Color::rgb(0xFFFFFF));
    REQUIRE(s.frame({{&dl, 1.0f}}) == Status::Ok);
    REQUIRE(s.frame({{&dl, 1.0f}}) == Status::Ok);
    const gfx::RendererStats a = s.renderer.stats();
    s.text.draw(dl, gfx::Font::Regular, 31, 4, 60, "XYZ", Color::rgb(0xFFFFFF));  // new glyphs
    const gfx::AtlasSource src = s.text.atlas();
    REQUIRE(src.dirtyBottom > src.dirtyTop);
    REQUIRE(s.frame({{&dl, 1.0f}}) == Status::Ok);
    const gfx::RendererStats b = s.renderer.stats();
    CHECK(b.atlasUploads == a.atlasUploads + 1);
    CHECK(b.fullAtlasUploads == a.fullAtlasUploads);  // only the dirty rows
    CHECK(b.atlasRowsUploaded - a.atlasRowsUploaded == src.dirtyBottom - src.dirtyTop);
    CHECK(b.atlasRowsUploaded - a.atlasRowsUploaded < gfx::TextSystem::kAtlasSize);
    CHECK(s.text.atlas().dirtyBottom <= s.text.atlas().dirtyTop);  // marked uploaded
    CHECK(s.release());
}

TEST_CASE("busy-slots-under-gpu-stall") {
    requireAdapter();
    CompositionWindow win(320, 200);
    DirectStack s;
    REQUIRE(s.create(win.hwnd(), 320, 200));
    gfx::DrawList scene = fixedScene(s.text);
    REQUIRE(s.frame({{&scene, 1.0f}}) == Status::Ok);
    REQUIRE(s.device.waitIdle(2000) == gfx::WaitResult::Completed);
    QueueBlocker blocker;
    REQUIRE(blocker.block(s.device.device(), s.device.queue()));
    // Both frame slots get used by work queued behind the stall; the next slot must report Busy, not reuse.
    // The test-only signaled override bypasses compositor pacing so this intentionally unpaced
    // renderer backpressure probe reaches beginFrame even if DXGI will not admit another Present.
    HANDLE unpaced = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    REQUIRE(unpaced != nullptr);
    int ok = 0, busy = 0;
    for (int i = 0; i < 4; ++i) {
        const Status st = s.frame({{&scene, 1.0f}}, nullptr, 50, unpaced);
        if (st == Status::Ok) ++ok;
        else if (st == Status::Busy) ++busy;
    }
    CloseHandle(unpaced);
    CHECK(ok <= 2);
    CHECK(busy >= 2);
    CHECK(s.device.stats().timeouts >= 2);
    CHECK(s.device.waitIdle(100) == gfx::WaitResult::Timeout);
    blocker.release();
    CHECK(s.device.waitIdle(5000) == gfx::WaitResult::Completed);
    CHECK(s.frame({{&scene, 1.0f}}) == Status::Ok);
    CHECK(s.release());
}

TEST_CASE("resize-after-idle") {
    requireAdapter();
    CompositionWindow win(320, 200);
    DirectStack s;
    REQUIRE(s.create(win.hwnd(), 320, 200));
    gfx::DrawList scene = fixedScene(s.text);
    REQUIRE(s.frame({{&scene, 1.0f}}) == Status::Ok);
    CHECK(!s.surface.fits(640, 400));
    REQUIRE(s.device.waitIdle(2000) == gfx::WaitResult::Completed);
    REQUIRE(s.surface.resizeBuffers(640, 400));
    CHECK(s.surface.capacityWidth() == 640 && s.surface.capacityHeight() == 400);
    REQUIRE(s.surface.setContentSize(200, 100));  // sub-rectangle: no reallocation
    CHECK(s.surface.width() == 200 && s.surface.height() == 100 && s.surface.capacityWidth() == 640);
    CHECK(s.frame({{&scene, 1.0f}}) == Status::Ok);
    CHECK(s.surface.bufferBytes() == 640ull * 400 * 4 * 2);
    CHECK(s.release());
}

TEST_CASE("device-removal") {
    requireAdapter();
    CompositionWindow win(320, 200);
    DirectStack s;
    REQUIRE(s.create(win.hwnd(), 320, 200));
    gfx::DrawList scene = fixedScene(s.text);
    REQUIRE(s.frame({{&scene, 1.0f}}) == Status::Ok);
    ComPtr<ID3D12Device5> d5;
    REQUIRE(SUCCEEDED(s.device.device()->QueryInterface(IID_PPV_ARGS(&d5))));
    d5->RemoveDevice();
    d5.Reset();
    CHECK(s.device.lost());
    CHECK(s.device.removedReason() == DXGI_ERROR_DEVICE_REMOVED);
    CHECK(WaitForSingleObject(s.device.removedEvent(), 2000) == WAIT_OBJECT_0);  // detected without rendering
    CHECK(s.device.waitIdle(1000) == gfx::WaitResult::DeviceRemoved);
    CHECK(s.device.waitFor(1, 0) == gfx::WaitResult::DeviceRemoved);
    CHECK(!s.device.isComplete(1));  // a removed fence never counts as completion
    CHECK(s.device.completedValue() == 0);
    // Bypass frame-latency pacing in this deliberate device-fault probe so renderer status is observed.
    HANDLE unpaced = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    REQUIRE(unpaced != nullptr);
    Status st = Status::Ok;
    for (int i = 0; i < 3 && st == Status::Ok; ++i) st = s.frame({{&scene, 1.0f}}, nullptr, 100, unpaced);
    CloseHandle(unpaced);
    CHECK(st == Status::DeviceLost);
    CHECK(s.release());  // removal permits release
    // A new device on the same adapter works once every reference to the removed one is gone.
    DirectStack again;
    REQUIRE(again.create(win.hwnd(), 320, 200));
    CHECK(again.frame({{&scene, 1.0f}}) == Status::Ok);
    CHECK(again.release());
}

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    parseArgs(argc, argv);
    installCrashReporterForArgs();
    return runAll(argc, argv);
}
