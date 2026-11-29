#include "fixture.h"

#include <array>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>

using namespace motchi;

namespace {
void rect(std::ostream& out, std::string_view id, RectF r) {
    out << id << ' ' << r.x << ' ' << r.y << ' ' << r.right() << ' ' << r.bottom() << '\n';
}

void widgets(std::ostream& out, const auto& list, clickgui::CategoryPanel& panel) {
    for (const auto& widget : list) {
        const RectF local = widget->rect();
        const auto id = widget->setting()->id();
        rect(out, "widget/" + id, local.translated(panel.offset));
        const auto hit = panel.hitTest({local.x + local.w * 0.5f, local.y + local.h * 0.5f});
        out << "hit/" << id << '/' << (hit == widget.get() ? "self" : hit ? "other" : "none") << '\n';
        if (const auto* group = dynamic_cast<const ui::SettingGroupWidget*>(widget.get()))
            widgets(out, group->children(), panel);
    }
}

void snapshot(std::ostream& out, visual::Fixture& f, std::string_view phase) {
    out << "phase/" << phase << '\n';
    for (size_t i = 0; i < f.layers.size(); ++i) {
        const auto* layer = f.layers[i];
        const auto label = std::to_string(i);
        rect(out, "layer/" + label, layer->bounds());
        out << "opacity/" << label << '/' << layer->opacity << '\n';
        std::set<std::array<float, 4>> clips;
        for (size_t j = 0; j < layer->geometry().size(); ++j) {
            const auto& g = layer->geometry().at(j);
            if ((g.flags & 0xF) == static_cast<uint32_t>(gfx::PrimitiveKind::Glyph)) continue;
            if (g.clip[0] > -1e7f)
                clips.insert({g.clip[0], g.clip[1], g.clip[2], g.clip[3]});
        }
        for (const auto& c : clips)
            rect(out, "clip/" + label, RectF::ltrb(c[0], c[1], c[2], c[3]).translated(layer->offset));
    }
    for (const auto& panel : f.gui->panels()) {
        for (const auto& row : panel->rows()) {
            const RectF local = row->rect();
            const auto id = row->module().id();
            rect(out, "row/" + id, local.translated(panel->offset));
            const auto hit = panel->hitTest({local.x + local.w * 0.5f, local.y + 1});
            out << "hit/" << id << '/' << (hit == row.get() ? "self" : hit ? "other" : "none") << '\n';
            if (phase != "opening") widgets(out, row->settings(), *panel);
        }
    }
}

void record(std::ostream& out, gfx::TextSystem& text) {
    out << std::fixed << std::setprecision(3);
    const auto p = ui::derivePalette(ui::kDefaultAccent);
    out << "palette";
    for (const auto c : {p.panelBg, p.panelBorder, p.moduleDisabled, p.moduleHover, p.moduleHoverBorder,
                         p.textPrimary, p.textHeader, p.textDisabled, p.textSecondary, p.accent, p.textActive,
                         p.sliderBg, p.accentDeep, p.accentLight, p.accentGlow, p.hairline, p.selection, p.shadow,
                         p.backdrop})
        out << '/' << std::hex << c.toRgbaHex();
    out << std::dec << '\n';
    for (const Vec2 viewport : {Vec2{854, 480}, Vec2{1920, 1080}, Vec2{2560, 1440}, Vec2{3840, 2160}}) {
        for (const float dpi : {1.0f, 1.25f, 1.5f, 2.0f}) {
            visual::Fixture f(text, viewport, dpi);
            const auto& m = f.theme.m();
            out << "case/" << viewport.x << '/' << viewport.y << '/' << dpi << '/' << m.scale << '/'
                << m.fontHeader << '/' << m.fontModule << '/' << m.fontSetting << '/' << m.fontSmall << '\n';
            f.frame(1.0 / 15.0);
            snapshot(out, f, "opening");
            f.settle();
            f.expand();
            f.frame(1.0 / 30.0);
            snapshot(out, f, "expanding");
            f.settle();
            snapshot(out, f, "expanded");
            f.expandControls();
            f.frame(1.0 / 30.0);
            snapshot(out, f, "controls-expanding");
            f.settle();
            snapshot(out, f, "controls-expanded");
        }
    }
}

#ifdef S01_REFERENCE_A
bool exportReference(const char* path, gfx::TextSystem& text) {
    visual::Fixture f(text, {visual::kCaptureWidth, visual::kCaptureHeight}, 1.0f);
    f.settleCapture();
    std::vector<gfx::GpuInstance> commands;
    for (const auto* layer : f.layers) {
        if (layer->stale(f.ctx)) return false;
        const size_t start = commands.size();
        commands.resize(start + layer->geometry().size());
        layer->geometry().emitTo(commands.data() + start, layer->offset, layer->opacity);
    }
    const auto atlas = text.atlas();
    const uint32_t header[] = {visual::kReferenceMagic, static_cast<uint32_t>(commands.size()), atlas.size};
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(header), sizeof header);
    out.write(reinterpret_cast<const char*>(commands.data()),
              static_cast<std::streamsize>(commands.size() * sizeof(gfx::GpuInstance)));
    out.write(reinterpret_cast<const char*>(atlas.pixels), static_cast<std::streamsize>(atlas.size) * atlas.size);
    return out.good();
}
#else
bool equivalent(const std::string& actual, const std::string& expected) {
    if (actual == expected) return true;
    std::istringstream a(actual), e(expected);
    std::string aId, eId;
    a >> aId;
    e >> eId;
    if (aId != eId || !(aId.starts_with("layer/") || aId.starts_with("clip/") ||
                         aId.starts_with("row/") || aId.starts_with("widget/"))) return false;
    for (int i = 0; i < 4; ++i) {
        float av = 0, ev = 0;
        if (!(a >> av) || !(e >> ev) || std::abs(av - ev) > 1.0f) return false;
    }
    return true;
}
#endif
}  // namespace

int main(int argc, char** argv) {
#ifdef S01_REFERENCE_A
    if (argc != 3) return 1;
#else
    if (argc != 2) return 1;
#endif
    // The atlas is 1 MiB on the heap. Its inline font metric caches also make TextSystem sizeable.
    auto text = std::make_unique<gfx::TextSystem>();
    if (!text->create()) {
        std::cerr << "BLOCKED: DirectWrite could not create the fixture fonts\n";
        return 3;
    }
#ifdef S01_REFERENCE_A
    if (!exportReference(argv[2], *text)) return 1;
    text = std::make_unique<gfx::TextSystem>();
    if (!text->create()) return 3;
    std::ofstream output(argv[1], std::ios::binary);
    record(output, *text);
    return output ? 0 : 1;
#else
    std::ifstream expected(argv[1]);
    if (!expected) {
        std::cerr << "Missing reference A baseline\n";
        return 1;
    }
    std::ostringstream actual;
    record(actual, *text);
    std::istringstream input(actual.str());
    size_t count = 0;
    std::string a, e;
    while (std::getline(input, a)) {
        ++count;
        if (!std::getline(expected, e) || !equivalent(a, e)) {
            std::cerr << "Mismatch at record " << count << "\nA: " << e << "\nPort: " << a << '\n';
            return 1;
        }
    }
    if (std::getline(expected, e)) return 1;
    std::cout << count << " records matched across 16 viewport/DPI pairs and five animation landmarks\n";
#endif
}
