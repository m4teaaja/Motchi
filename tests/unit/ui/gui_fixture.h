// Reference A: native/tests/gui_fixture.h (SHA-256 622d90c2ea1bea9821b64bac13f4e60fa09dafff9314289f30a3af0050050626).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
// Drives the real Click GUI the way OverlayHost does every frame - animation step, update,
// layout and painting into the layers' draw lists, input routing - without a window or a GPU.
#include <memory>
#include <vector>

#include "motchi/model/demo_modules.h"
#include "motchi/model/module_registry.h"
#include "motchi/clickgui/click_gui.h"
#include "motchi/gfx/text_system.h"
#include "motchi/ui/animation.h"
#include "motchi/ui/theme.h"
#include "motchi/ui/widget.h"
#include "motchi/ui/widgets/setting_group.h"
#include "mock_platform.h"

namespace motchi::test {

struct GuiFixture {
    ui::Theme theme;
    gfx::TextSystem text;
    ui::Animator animator;
    ui::UiContext ctx;
    app::ModuleRegistry registry;
    app::GuiState state;
    std::unique_ptr<clickgui::ClickGui> gui;
    Vec2 viewport{1600, 900};
    MockClock clock;
    double& now = clock.now;
    MockClipboard clipboard;
    double nextFrameAt = 0;
    // Mirrors OverlayHost: committing the GUI-scale setting rescales the theme and relayouts.
    bool liveScale = true;

    explicit GuiFixture(float scale = 1.0f) {
        text.create();
        theme.configure(ui::kDefaultAccent, scale);
        ctx.theme = &theme;
        ctx.text = &text;
        ctx.animator = &animator;
        ctx.clipboard = &clipboard;
        ctx.now = now;
        animator.setClock(&ctx.now);
        app::registerModules(registry, {});
        gui = std::make_unique<clickgui::ClickGui>(ctx, animator, registry, nullptr, state);
        registry.setListener([this](app::Module* m, app::Setting* s) { onChanged(m, s); });
        gui->setViewport(viewport.x, viewport.y);
        gui->open();
        settle();
    }

    void onChanged(app::Module* m, app::Setting* s) {
        if (liveScale && s && s->id() == app::client_ids::kScale) {
            theme.configure(ui::kDefaultAccent, static_cast<float>(static_cast<app::NumberSetting*>(s)->value()));
            gui->setViewport(viewport.x, viewport.y);
        }
        gui->onSettingChanged(m);
    }

    void frame(double dt = 1.0 / 60.0) {
        clock.step(dt);
        nextFrameAt = gui->buildFrame(now).nextFrameAt;
    }
    void settle(int frames = 90) {
        for (int i = 0; i < frames; ++i) frame();
    }

    // Input in viewport (screen) pixels.
    void move(Vec2 p) {
        ctx.now = now;
        gui->mouseMove(p);
    }
    void press(Vec2 p, ui::MouseButton b = ui::MouseButton::Left) {
        ctx.now = now;
        gui->mouseButton(b, true, p, 0);
    }
    void release(Vec2 p, ui::MouseButton b = ui::MouseButton::Left) {
        ctx.now = now;
        gui->mouseButton(b, false, p, 0);
    }
    void click(Vec2 p, ui::MouseButton b = ui::MouseButton::Left) {
        press(p, b);
        release(p, b);
    }

    clickgui::CategoryPanel& panel(app::Category c) { return *gui->panel(c); }

    clickgui::ModuleRow* row(const char* moduleId) {
        for (const auto& p : gui->panels())
            for (const auto& r : p->rows())
                if (r->module().id() == moduleId) return r.get();
        return nullptr;
    }

    static ui::SettingWidget* findIn(const std::vector<std::unique_ptr<ui::SettingWidget>>& list, const char* id) {
        for (const auto& w : list) {
            if (w->setting() && w->setting()->id() == id) return w.get();
            if (auto* g = dynamic_cast<ui::SettingGroupWidget*>(w.get()))
                if (ui::SettingWidget* c = findIn(g->children(), id)) return c;
        }
        return nullptr;
    }

    template <class W>
    W* widget(const char* moduleId, const char* settingId) {
        clickgui::ModuleRow* r = row(moduleId);
        return r ? dynamic_cast<W*>(findIn(r->settings(), settingId)) : nullptr;
    }

    // Local (column) coordinates -> screen coordinates.
    Vec2 screen(app::Category c, Vec2 local) { return panel(c).offset + local; }
    static Vec2 center(const RectF& r) { return {r.x + r.w * 0.5f, r.y + r.h * 0.5f}; }
};

}  // namespace motchi::test
