#include "../../integration/gfx/direct_render.h"
#include "fixture.h"

#include <fstream>
#include <string>

using namespace motchi;
using namespace motchi::gfxtest;

namespace {
constexpr UINT kWidth = visual::kCaptureWidth, kHeight = visual::kCaptureHeight;
std::string referencePath;

std::vector<uint8_t> render() {
    requireAdapter();
    CompositionWindow window(kWidth, kHeight);
    REQUIRE(window.hwnd());
    // Keep GPU ownership in the test thread through fence completion, including on failed checks.
    DirectStack stack;
    REQUIRE(stack.create(window.hwnd(), kWidth, kHeight));
    std::vector<gfx::GpuInstance> commands;
    std::vector<uint8_t> referenceAtlas;
    gfx::AtlasSource atlas;
    if (referencePath.empty()) {
        visual::Fixture scene(stack.text, {kWidth, kHeight}, 1.0f);
        scene.settleCapture();
        for (const auto* layer : scene.layers) {
            REQUIRE(!layer->stale(scene.ctx));
            const size_t start = commands.size();
            commands.resize(start + layer->geometry().size());
            layer->geometry().emitTo(commands.data() + start, layer->offset, layer->opacity);
        }
        atlas = stack.text.atlas();
    } else {
        std::ifstream ref(referencePath, std::ios::binary);
        uint32_t header[3]{};
        REQUIRE(ref.read(reinterpret_cast<char*>(header), sizeof header));
        REQUIRE(header[0] == visual::kReferenceMagic && header[1] > 0 && header[1] <= gfx::Renderer::kMaxInstances &&
                header[2] == gfx::TextSystem::kAtlasSize);
        commands.resize(header[1]);
        referenceAtlas.resize(static_cast<size_t>(header[2]) * header[2]);
        REQUIRE(ref.read(reinterpret_cast<char*>(commands.data()),
                         static_cast<std::streamsize>(commands.size() * sizeof(gfx::GpuInstance))));
        REQUIRE(ref.read(reinterpret_cast<char*>(referenceAtlas.data()),
                         static_cast<std::streamsize>(referenceAtlas.size())));
        REQUIRE(ref.peek() == std::char_traits<char>::eof());
        atlas = {referenceAtlas.data(), header[2], 0, header[2]};
    }
    auto& surface = stack.surface;
    if (const HANDLE ready = surface.frameLatencyWaitable()) WaitForSingleObject(ready, 100);
    CompositionWindow::pump();
    REQUIRE(stack.renderer.beginFrame(stack.device, 100, nullptr) == gfx::Renderer::Status::Ok);
    auto* dst = stack.renderer.mapInstances(commands.size());
    REQUIRE(dst);
    std::memcpy(dst, commands.data(), commands.size() * sizeof(gfx::GpuInstance));
    const UINT index = surface.currentIndex();
    bool uploaded = false;
    const auto status =
        stack.renderer.endFrame(stack.device, surface, commands.size(), {}, atlas, 0.82f, uploaded);
    CHECK(status == gfx::Renderer::Status::Ok);
    CHECK(stack.renderer.timings().drawCalls == 1);
    std::vector<uint8_t> pixels;
    UINT width = 0, height = 0;
    const bool copied = status == gfx::Renderer::Status::Ok && stack.readback(index, pixels, width, height);
    REQUIRE(stack.release());
    REQUIRE(copied && width == kWidth && height == kHeight);
    REQUIRE(pixels.size() == static_cast<size_t>(kWidth) * kHeight * 4);
    return pixels;
}
}  // namespace

TEST_CASE("capture") {
    const auto px = render();
    // Copy/format smoke covers the whole buffer. Byte parity has a separate lane.
    size_t violations = 0;
    size_t opaque = 0;
    for (size_t i = 0; i < px.size(); i += 4) {
        const auto alpha = px[i + 3];
        violations += px[i] > alpha || px[i + 1] > alpha || px[i + 2] > alpha;
        opaque += alpha == 255;
    }
    CHECK(violations == 0);
    CHECK(opaque > 0 && opaque < px.size() / 4);
    const std::string origin = referencePath.empty() ? "clickgui-" : "clickgui-reference-a-";
    const auto path = outPath(origin + args().adapterName + "-854x480.bgra");
    REQUIRE(!path.empty());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(px.data()), static_cast<std::streamsize>(px.size()));
    CHECK(out.good());
}

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    parseArgs(argc, argv);
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string_view(argv[i]) == "--reference") referencePath = argv[++i];
    installCrashReporterForArgs();
    return runAll(argc, argv);
}
