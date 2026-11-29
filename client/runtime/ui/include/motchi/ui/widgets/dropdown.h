// Reference A: native/src/ui/widgets/dropdown.h (SHA-256 61d02189106a39a12bfbe7514abf496d9aec17baf9740777fe6ffa587c88aab1).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <string>

#include "motchi/model/setting.h"
#include "motchi/ui/widget.h"

namespace motchi::ui {

// Inline-expanding dropdown. Single-choice closes on selection; multi-choice stays open.
class DropdownWidget final : public SettingWidget {
public:
    DropdownWidget(WidgetEnv& env, app::ChoiceSetting& s);
    DropdownWidget(WidgetEnv& env, app::MultiChoiceSetting& s);

    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onMouseMove(UiContext& ctx, Vec2 p) override;
    void onHover(UiContext&, bool h) override;

    [[nodiscard]] bool isOpen() const { return open_.isOpen(); }

protected:
    float measure(UiContext& ctx, float width) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;

private:
    [[nodiscard]] size_t optionCount() const;
    [[nodiscard]] const std::string& option(size_t i) const;
    [[nodiscard]] bool isSelected(size_t i) const;
    [[nodiscard]] RectF headerRect(const Metrics& m) const;
    [[nodiscard]] int optionAt(Vec2 p, const Metrics& m) const;

    app::ChoiceSetting* single_ = nullptr;
    app::MultiChoiceSetting* multi_ = nullptr;
    Expander open_;
    int hoverOption_ = -1;
    bool headerHovered_ = false;
    std::string summary_;
};

}  // namespace motchi::ui
