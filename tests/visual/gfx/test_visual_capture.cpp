// Visual reference capture of fixed geometry (S02 fixture record). Renders a deterministic scene through the
// product renderer and composition swap chain, reads back the presented buffer, checks analytic expectations
// (premultiplied colors of fills, gradient, rounded border, shadow, checker, hue bar, clip, opacity and text
// coverage) with small tolerances, and writes a PNG plus a text probe record for review. Independently authored.
#include <wincodec.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "../../integration/gfx/direct_render.h"

using namespace motchi;
using namespace motchi::gfxtest;
using Status = gfx::Renderer::Status;

namespace {

constexpr UINT kW = 320, kH = 200;

struct Probe {
    const char* name;
    int x, y;
    int b, g, r, a;  // expected premultiplied BGRA
    int tol;
};

// Expected values follow from shaders/ui.hlsl evaluated at pixel centers (premultiplied output).
const Probe kProbes[] = {
    {"solid-red", 40, 30, 0, 0, 255, 255, 1},
    {"half-white", 110, 30, 128, 128, 128, 128, 2},
    {"gradient-mid", 230, 30, 128, 128, 128, 255, 4},
    {"gradient-start", 151, 30, 1, 1, 1, 255, 4},
    {"rounded-fill", 50, 85, 255, 0, 0, 255, 1},
    {"rounded-border", 11, 85, 255, 255, 255, 255, 2},
    {"rounded-corner-outside", 10, 60, 0, 0, 0, 0, 1},
    {"shadow-core", 140, 85, 0, 0, 0, 200, 3},
    {"shadow-outside", 97, 85, 0, 0, 0, 0, 1},  // between the rounded rect (ends at 90) and the blurred quad (101)
    {"checker-a", 194, 64, 255, 255, 255, 255, 1},
    {"checker-b", 202, 64, 0, 0, 0, 255, 1},
    {"hue-green", 70, 140, 0, 255, 0, 255, 12},
    {"clip-inside", 25, 175, 0, 255, 255, 255, 1},
    {"clip-outside", 60, 175, 0, 0, 0, 0, 0},
    {"opacity-half-green", 280, 120, 0, 128, 0, 128, 2},
    {"empty", 5, 195, 0, 0, 0, 0, 0},
};

void scene(gfx::TextSystem& text, gfx::DrawList& dl, gfx::DrawList& half) {
    dl.rect(RectF{10, 10, 60, 40}, Color::rgb(0xFF0000));
    dl.rect(RectF{80, 10, 60, 40}, Color::rgb(0xFFFFFF, 128));
    dl.gradient(RectF{150, 10, 160, 40}, Color::rgb(0x000000), Color::rgb(0xFFFFFF), false);
    dl.rect(RectF{10, 60, 80, 50}, Color::rgb(0x0000FF), 10, Color::rgb(0xFFFFFF), 3);
    dl.shadow(RectF{110, 70, 60, 30}, Color::rgb(0x000000, 200), 0, 8);
    dl.checker(RectF{190, 60, 64, 48}, 0, 8, Color::rgb(0xFFFFFF), Color::rgb(0x000000));
    dl.hueBar(RectF{10, 130, 180, 20}, 0);
    dl.pushClip(RectF{10, 160, 30, 30});
    dl.rect(RectF{0, 160, 100, 30}, Color::rgb(0xFFFF00));
    dl.popClip();
    text.draw(dl, gfx::Font::Regular, 20, 200, 150, "Motchi 144", Color::rgb(0xFFFFFF));
    half.rect(RectF{260, 110, 40, 20}, Color::rgb(0x00FF00));
}

bool writePng(const std::string& path, const std::vector<uint8_t>& premul, UINT w, UINT h) {
    std::vector<uint8_t> straight(premul);
    for (size_t i = 0; i < straight.size(); i += 4) {
        const unsigned a = straight[i + 3];
        for (int c = 0; c < 3; ++c)
            straight[i + c] = a ? static_cast<uint8_t>(std::min(255u, (straight[i + c] * 255u + a / 2) / a)) : 0;
    }
    const std::wstring wpath(path.begin(), path.end());
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
           SUCCEEDED(f->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
           SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
           SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
           SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
           fmt == GUID_WICPixelFormat32bppBGRA &&
           SUCCEEDED(frame->WritePixels(h, w * 4, static_cast<UINT>(straight.size()), straight.data())) &&
           SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
}

}  // namespace

TEST_CASE("fixed-geometry-capture") {
    requireAdapter();
    CompositionWindow win(kW, kH);
    DirectStack s;
    REQUIRE(s.create(win.hwnd(), kW, kH));
    gfx::DrawList dl, half;
    scene(s.text, dl, half);
    UINT index = 0;
    REQUIRE(s.frame({{&dl, 1.0f}, {&half, 0.5f}}, &index) == Status::Ok);
    CHECK(s.renderer.timings().drawCalls == 1);
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    REQUIRE(s.readback(index, px, w, h));
    REQUIRE(w == kW && h == kH);
    auto at = [&](int x, int y) { return &px[(static_cast<size_t>(y) * w + static_cast<size_t>(x)) * 4]; };

    std::string record = "# S02 visual reference: fixed geometry, " + args().adapterName + " adapter, " +
                         std::to_string(kW) + "x" + std::to_string(kH) + ", premultiplied BGRA8\n";
    char line[200];
    std::snprintf(line, sizeof line, "# fonts: regular=%ls semibold=%ls mono=%ls icons=%ls\n",
                  s.text.family(gfx::Font::Regular).data(), s.text.family(gfx::Font::SemiBold).data(),
                  s.text.family(gfx::Font::Mono).data(),
                  s.text.hasIcons() ? s.text.family(gfx::Font::Icons).data() : L"(none)");
    record += line;
    for (const Probe& p : kProbes) {
        const uint8_t* v = at(p.x, p.y);
        const bool ok = std::abs(v[0] - p.b) <= p.tol && std::abs(v[1] - p.g) <= p.tol &&
                        std::abs(v[2] - p.r) <= p.tol && std::abs(v[3] - p.a) <= p.tol;
        CHECK(ok);
        if (!ok)
            std::fprintf(stderr, "probe %s at (%d,%d): got %d,%d,%d,%d expected %d,%d,%d,%d +-%d\n", p.name, p.x, p.y,
                         v[0], v[1], v[2], v[3], p.b, p.g, p.r, p.a, p.tol);
        std::snprintf(line, sizeof line, "probe %-24s (%3d,%3d) bgra=%3d,%3d,%3d,%3d expected=%3d,%3d,%3d,%3d tol=%d %s\n",
                      p.name, p.x, p.y, v[0], v[1], v[2], v[3], p.b, p.g, p.r, p.a, p.tol, ok ? "ok" : "MISMATCH");
        record += line;
    }
    // Text: glyph coverage inside the label box, nothing below it.
    int maxA = 0;
    for (int y = 130; y < 156; ++y)
        for (int x = 200; x < 310; ++x) maxA = std::max(maxA, int(at(x, y)[3]));
    CHECK(maxA >= 200);
    int stray = 0;
    for (int y = 156 + 6; y < 200; ++y)
        for (int x = 200; x < 310; ++x) stray += at(x, y)[3] != 0;
    CHECK(stray == 0);
    // Premultiplied invariant: no color channel exceeds alpha.
    int violations = 0;
    for (size_t i = 0; i < px.size(); i += 4) violations += (px[i] > px[i + 3] + 1 || px[i + 1] > px[i + 3] + 1 || px[i + 2] > px[i + 3] + 1);
    CHECK(violations == 0);
    std::snprintf(line, sizeof line, "text max coverage=%d stray=%d premultiplied-violations=%d\n", maxA, stray, violations);
    record += line;
    writeText("visual-capture-" + args().adapterName + "-probes.txt", record);
    const std::string png = outPath("visual-capture-" + args().adapterName + ".png");
    if (!png.empty()) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        CHECK(writePng(png, px, w, h));
    }
    CHECK(s.release());
}

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    parseArgs(argc, argv);
    installCrashReporterForArgs();
    return runAll(argc, argv);
}
