// Reference A: native/src/ui/widgets/preset_bar.cpp (SHA-256 0daa820d33a48f6994bef46f6a64e0622f1f1050f2cdcd163d03ef4a60360102).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/widgets/preset_bar.h"

#include <algorithm>

namespace motchi::ui {

namespace {
template <class Store>
bool canDispatchPresets(const Store* store) {
    // S03 currently exposes no proof that both worker and owner mailbox are configured.
    if constexpr (requires { store->hasAsyncOwnerDispatch(); }) {
        return store && store->hasAsyncOwnerDispatch();
    }
    return false;
}
}  // namespace

PresetBarWidget::PresetBarWidget(WidgetEnv& env, app::PresetsSetting& s)
    : SettingWidget(env, &s), config_(canDispatchPresets(env.config) ? env.config : nullptr), registry_(env.registry), unavailable_(env.config && !config_) {
    name_.accept = [](uint32_t cp) {
        return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9') || cp == ' ' ||
               cp == '_' || cp == '-';
    };
    save_ = std::make_unique<IconButton>(env.inv, env.animator, icons::Save, "Save preset", "S",
                                         [this] { if (ctx_) save(*ctx_); });
    load_ = std::make_unique<IconButton>(env.inv, env.animator, icons::Download, "Load preset", "L",
                                         [this] { if (ctx_) load(*ctx_); });
    delete_ = std::make_unique<IconButton>(env.inv, env.animator, icons::Delete, "Delete preset", "X",
                                           [this] { if (ctx_) remove(*ctx_); });
}

void PresetBarWidget::refreshList() {
    listDirty_ = false;
    if (!config_) return;
    // Directory listing runs on the persistence worker; the result arrives on the overlay thread.
    config_->listPresetsAsync([this](std::vector<std::string> list) {
        const std::string keep = selected_ >= 0 && static_cast<size_t>(selected_) < presets_.size() ? presets_[selected_] : "";
        presets_ = std::move(list);
        auto it = std::find(presets_.begin(), presets_.end(), keep);
        selected_ = it != presets_.end() ? static_cast<int>(it - presets_.begin()) : -1;
        if (hoverRow_ >= static_cast<int>(presets_.size())) hoverRow_ = -1;
        relayout();
    });
}

std::string PresetBarWidget::targetName() const {
    if (!name_.text().empty()) return name_.text();
    if (selected_ >= 0 && static_cast<size_t>(selected_) < presets_.size()) return presets_[selected_];
    return {};
}

float PresetBarWidget::measure(UiContext& ctx, float) {
    ctx_ = &ctx;
    if (listDirty_) refreshList();
    const Metrics& m = ctx.m();
    const size_t rows = std::max<size_t>(1, std::min(presets_.size(), kMaxRows));
    return m.checkboxHeight + 4 * m.scale + static_cast<float>(rows) * m.optionRowHeight + m.padding;
}

void PresetBarWidget::place(UiContext& ctx) {
    const Metrics& m = ctx.m();
    const float b = m.checkboxHeight;
    const float gap = 3 * m.scale;
    const float y = content_.y + 1 * m.scale;
    float x = content_.right() - m.padding * 0.5f - b;
    delete_->layout(ctx, x, y, b);
    x -= b + gap;
    load_->layout(ctx, x, y, b);
    x -= b + gap;
    save_->layout(ctx, x, y, b);
    nameBox_ = {content_.x + m.padding * 0.5f, y, x - gap - content_.x - m.padding * 0.5f, b};
    list_ = {content_.x + m.padding * 0.5f, y + b + 3 * m.scale, content_.w - m.padding,
             content_.bottom() - (y + b + 3 * m.scale) - m.padding * 0.5f};
    const bool valid = config_ && app::ConfigStore::isValidPresetName(targetName());
    save_->setEnabled(config_ && app::ConfigStore::isValidPresetName(name_.text()));
    load_->setEnabled(valid);
    delete_->setEnabled(valid);
}

int PresetBarWidget::rowAt(Vec2 p) const {
    if (!list_.contains(p) || presets_.empty() || !ctx_) return -1;
    const int i = static_cast<int>((p.y - list_.y) / ctx_->m().optionRowHeight);
    return i >= 0 && static_cast<size_t>(i) < std::min(presets_.size(), kMaxRows) ? i : -1;
}

void PresetBarWidget::draw(UiContext& ctx, gfx::DrawList& dl) {
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    paintTextEdit(ctx, dl, *inv_, name_, nameBox_, isFocused(ctx), hover_.value(), "Preset name", nameScroll_);
    save_->paint(ctx, dl);
    load_->paint(ctx, dl);
    delete_->paint(ctx, dl);

    if (presets_.empty()) {
        drawText(ctx, dl, gfx::Font::Regular, m.fontSmall,
                 RectF{list_.x + m.padding, list_.y, list_.w - m.padding * 2, m.optionRowHeight},
                 unavailable_ ? "Presets unavailable" : "No presets saved yet",
                 p.textDisabled);
        return;
    }
    for (size_t i = 0; i < presets_.size() && i < kMaxRows; ++i) {
        const RectF row{list_.x, list_.y + static_cast<float>(i) * m.optionRowHeight, list_.w, m.optionRowHeight};
        const bool sel = static_cast<int>(i) == selected_, hov = static_cast<int>(i) == hoverRow_;
        if (sel || hov)
            dl.rect(row.inset(0, 1 * m.scale), sel ? p.moduleHover : p.moduleDisabled, m.rowRadius,
                    sel ? p.moduleHoverBorder : p.panelBorder, m.border);
        if (sel) dl.rect(RectF{row.x + m.padding * 0.5f, row.y + row.h * 0.3f, 2 * m.scale, row.h * 0.4f}, p.accent);
        drawText(ctx, dl, gfx::Font::Regular, m.fontSetting, RectF{row.x + m.padding * 2, row.y, row.w - m.padding * 3, row.h},
                 presets_[i], sel ? p.textActive : (hov ? p.textPrimary : p.textSecondary));
    }
}

Widget* PresetBarWidget::hitChildren(Vec2 p) {
    for (IconButton* b : {save_.get(), load_.get(), delete_.get()})
        if (Widget* w = b->hitTest(p)) return w;
    return this;
}

void PresetBarWidget::onHover(UiContext&, bool h) {
    hover_.setTarget(h ? 1.0f : 0.0f);
    if (!h && hoverRow_ != -1) {
        hoverRow_ = -1;
        repaint();
    }
}

void PresetBarWidget::onMouseMove(UiContext&, Vec2 p) {
    const int r = rowAt(p);
    if (r != hoverRow_) {
        hoverRow_ = r;
        repaint();
    }
}

bool PresetBarWidget::onMouseDown(UiContext& ctx, const MouseEvent& e) {
    if (e.button != MouseButton::Left) return false;
    if (nameBox_.contains(e.pos)) {
        ctx.setFocus(this);
        name_.setCaret(textEditHit(ctx, name_, nameBox_, nameScroll_, e.pos.x), false);
        name_.lastActivity = ctx.now;
        repaint();
        return true;
    }
    const int r = rowAt(e.pos);
    if (r >= 0) {
        selected_ = r;
        name_.setText(presets_[static_cast<size_t>(r)]);
        ctx.clearFocusIf(this);
        relayout();
    }
    return true;
}

bool PresetBarWidget::onKey(UiContext& ctx, const KeyEvent& e) {
    if (e.key == keys::Return || e.key == keys::KpEnter) {
        if (config_) save(ctx);
        else if (unavailable_ && ctx.notify) ctx.notify("Presets unavailable", "An asynchronous config store is required.");
        ctx.setFocus(nullptr);
        return true;
    }
    if (e.key == keys::Escape || e.key == keys::Tab) {
        ctx.setFocus(nullptr);
        return true;
    }
    bool changed = false;
    const bool used = name_.handleKey(e, changed, ctx.clipboard);
    name_.lastActivity = ctx.now;
    if (changed) relayout();
    else repaint();
    return used;
}

bool PresetBarWidget::onChar(UiContext& ctx, uint32_t cp) {
    if (name_.insertCodepoint(cp)) relayout();
    name_.lastActivity = ctx.now;
    return true;
}

void PresetBarWidget::onFocus(UiContext&, bool) { repaint(); }

void PresetBarWidget::discardDraft() {
    name_.setText(selected_ >= 0 ? presets_[static_cast<size_t>(selected_)] : "");
    relayout();
}

// Preset file operations run on the persistence worker; completions run on the overlay thread
// while this widget exists (the mailbox is closed before the GUI is destroyed).

void PresetBarWidget::save(UiContext& ctx) {
    const std::string name = name_.text();
    if (!config_ || !registry_ || !app::ConfigStore::isValidPresetName(name)) return;
    UiContext* c = &ctx;
    config_->savePresetAsync(name, *registry_, [this, c, name](bool ok) {
        if (c->notify) c->notify(ok ? "Preset saved" : "Preset not saved", name);
        refreshListSelecting(name);  // selects the saved preset once the list arrives
    });
}

void PresetBarWidget::refreshListSelecting(const std::string& name) {
    if (!config_) return;
    config_->listPresetsAsync([this, name](std::vector<std::string> list) {
        presets_ = std::move(list);
        auto it = std::find(presets_.begin(), presets_.end(), name);
        selected_ = it != presets_.end() ? static_cast<int>(it - presets_.begin()) : -1;
        relayout();
    });
}

void PresetBarWidget::load(UiContext& ctx) {
    const std::string name = targetName();
    if (!config_ || !registry_ || name.empty()) return;
    UiContext* c = &ctx;
    app::ModuleRegistry* registry = registry_;
    config_->loadPresetAsync(name, [c, registry, name](std::optional<json::Value> modules) {
        if (modules) app::ConfigStore::applyPreset(*modules, *registry);
        if (c->notify) c->notify(modules ? "Preset loaded" : "Preset not found", name);
    });
}

void PresetBarWidget::remove(UiContext& ctx) {
    const std::string name = targetName();
    if (!config_ || name.empty()) return;
    UiContext* c = &ctx;
    config_->deletePresetAsync(name, [this, c, name](bool ok) {
        if (c->notify) c->notify(ok ? "Preset deleted" : "Preset not found", name);
        refreshList();
    });
    name_.setText("");
    selected_ = -1;
    relayout();
}

}  // namespace motchi::ui
