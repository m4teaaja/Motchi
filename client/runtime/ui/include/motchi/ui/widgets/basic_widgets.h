// Reference A: native/src/ui/widgets/basic_widgets.h (SHA-256 48bade9325bebaa7f66a1c2ef58a66f15830e79ac0fec7776c89098bfe6d1bac).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <functional>
#include <string>

#include "motchi/model/setting.h"
#include "motchi/ui/widget.h"

namespace motchi::ui {

class CheckboxWidget final : public SettingWidget {
public:
    CheckboxWidget(WidgetEnv& env, app::BoolSetting& s);
    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onHover(UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }

protected:
    float measure(UiContext& ctx, float width) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;

private:
    app::BoolSetting& s_;
    Anim check_;
};

class KeybindWidget final : public SettingWidget {
public:
    KeybindWidget(WidgetEnv& env, app::KeybindSetting& s);
    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    bool onKey(UiContext& ctx, const KeyEvent& e) override;
    void onFocus(UiContext&, bool focused) override;
    void onHover(UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }

protected:
    float measure(UiContext& ctx, float width) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;

private:
    app::KeybindSetting& s_;
    bool listening_ = false;
    std::string keyText_;
    float keyTextWidth_ = 0;
};

class ActionWidget final : public SettingWidget {
public:
    ActionWidget(WidgetEnv& env, app::ActionSetting& s);
    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onHover(UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }

protected:
    float measure(UiContext& ctx, float width) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;

private:
    app::ActionSetting& s_;
    Anim press_;
};

// Small square button with an icon glyph. Reusable outside settings (search bar, presets).
class IconButton final : public Widget {
public:
    IconButton(Invalidation& inv, Animator& animator, uint32_t icon, std::string tooltip, std::string fallback,
               std::function<void()> onClick);
    float layout(UiContext& ctx, float x, float y, float size) override;
    void paint(UiContext& ctx, gfx::DrawList& dl) override;
    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onHover(UiContext&, bool h) override { hover_.setTarget(h ? 1.0f : 0.0f); }
    [[nodiscard]] std::string_view tooltip() const override { return tooltip_; }
    void setEnabled(bool e);

private:
    uint32_t icon_;
    std::string tooltip_, fallback_;
    std::function<void()> onClick_;
    Anim hover_, press_;
    bool enabled_ = true;
};

}  // namespace motchi::ui
