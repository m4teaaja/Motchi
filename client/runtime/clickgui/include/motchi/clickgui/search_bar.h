// Reference A: native/src/clickgui/search_bar.h (SHA-256 a4c688e7ac0d44a6a7df3e57858851ae4034052a7dd783cb4cdb4af275db8c23).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <functional>
#include <string>

#include "motchi/ui/widget.h"
#include "motchi/ui/widgets/text_field.h"

namespace motchi::clickgui {

// Centred module search field near the bottom of the screen.
class SearchBar final : public ui::Layer {
public:
    explicit SearchBar(ui::Animator& animator);

    [[nodiscard]] RectF localBounds() const override { return {0, 0, width_, height_}; }
    ui::Widget* hitTest(Vec2 local) override;
    [[nodiscard]] ui::Widget* field() { return &field_; }
    [[nodiscard]] const ui::Widget* field() const { return &field_; }
    [[nodiscard]] const std::string& query() const { return field_.edit.text(); }
    void clear();

    std::function<void(const std::string&)> onChanged;

protected:
    void layout(ui::UiContext& ctx) override;
    void paint(ui::UiContext& ctx, gfx::DrawList& dl) override;

private:
    class Field final : public ui::Widget {
    public:
        Field(SearchBar& owner, ui::Animator& animator);
        float layout(ui::UiContext& ctx, float x, float y, float width) override;
        void paint(ui::UiContext& ctx, gfx::DrawList& dl) override;
        bool onMouseDown(ui::UiContext& ctx, const ui::MouseEvent& e) override;
        void onMouseDrag(ui::UiContext& ctx, Vec2 p) override;
        bool onKey(ui::UiContext& ctx, const ui::KeyEvent& e) override;
        bool onChar(ui::UiContext& ctx, uint32_t cp) override;
        void onFocus(ui::UiContext& ctx, bool focused) override;
        void onFocusCancelled(ui::UiContext& ctx) override;
        void onHover(ui::UiContext&, bool h) override { hover.setTarget(h ? 1.0f : 0.0f); }

        ui::TextEdit edit{48};
        ui::Anim hover, focus;
        float scroll = 0;

    private:
        [[nodiscard]] RectF editBox(const ui::Metrics& m) const;
        void changed();
        SearchBar& owner_;
    };

    Field field_;
    float width_ = 0, height_ = 0;
};

}  // namespace motchi::clickgui
