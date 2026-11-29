// Reference A: native/src/ui/widgets/preset_bar.h (SHA-256 d6a9c808412adb7e77272727ae5f485864b40e93eeb4a727b3a8eeb23727dfd5).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "motchi/config/config_store.h"
#include "motchi/model/setting.h"
#include "motchi/ui/widget.h"
#include "motchi/ui/widgets/basic_widgets.h"
#include "motchi/ui/widgets/text_field.h"

namespace motchi::ui {

// Preset management: name input, save / load / delete buttons and the list of saved presets.
class PresetBarWidget final : public SettingWidget {
public:
    PresetBarWidget(WidgetEnv& env, app::PresetsSetting& s);

    bool onMouseDown(UiContext& ctx, const MouseEvent& e) override;
    void onMouseMove(UiContext& ctx, Vec2 p) override;
    void onHover(UiContext& ctx, bool h) override;
    bool onKey(UiContext& ctx, const KeyEvent& e) override;
    bool onChar(UiContext& ctx, uint32_t cp) override;
    void onFocus(UiContext& ctx, bool focused) override;
    void discardDraft() override;

protected:
    float measure(UiContext& ctx, float width) override;
    void place(UiContext& ctx) override;
    void draw(UiContext& ctx, gfx::DrawList& dl) override;
    Widget* hitChildren(Vec2 p) override;
    [[nodiscard]] bool reachChildren(const Widget* w) const override {
        return w == save_.get() || w == load_.get() || w == delete_.get();
    }

private:
    static constexpr size_t kMaxRows = 8;
    void refreshList();
    void refreshListSelecting(const std::string& name);
    void save(UiContext& ctx);
    void load(UiContext& ctx);
    void remove(UiContext& ctx);
    [[nodiscard]] std::string targetName() const;
    [[nodiscard]] int rowAt(Vec2 p) const;

    app::ConfigStore* config_;
    app::ModuleRegistry* registry_;
    UiContext* ctx_ = nullptr;  // set on first layout; used by button callbacks
    TextEdit name_{32};
    float nameScroll_ = 0;
    std::vector<std::string> presets_;
    int selected_ = -1, hoverRow_ = -1;
    bool listDirty_ = true;
    const bool unavailable_;
    std::unique_ptr<IconButton> save_, load_, delete_;
    RectF nameBox_, list_;
};

}  // namespace motchi::ui
