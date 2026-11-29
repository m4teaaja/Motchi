// Reference A: native/src/clickgui/click_gui.cpp (SHA-256 f10d0112134c04da69c9a7abfa9687d08663e8809cd66601c3b4a240e0b67e9c).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/clickgui/click_gui.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "motchi/core/utf8.h"
#include "motchi/ui/widgets/setting_factory.h"

namespace motchi::clickgui {

using namespace ui;

namespace {
constexpr double kTooltipDelay = 0.55;
constexpr float kBaseColumnWidth = 167.0f, kBaseColumnSpacing = 4.5f;
}  // namespace

// ---------------------------------------------------------------- backdrop / tooltip

void BackdropLayer::paint(UiContext& ctx, gfx::DrawList& dl) {
    dl.rect(RectF{0, 0, size.x, size.y}, ctx.pal().backdrop.withAlpha(std::clamp(strength, 0.0f, 0.95f)));
}

TooltipLayer::TooltipLayer(Animator&) { opacity = 0; }

void TooltipLayer::show(std::string_view text) {
    if (shown_ && text_ == text) return;
    text_.assign(text);
    shown_ = true;
    inv.markLayout();
}

void TooltipLayer::hide() {
    if (!shown_) return;
    shown_ = false;
    inv.markPaint();
}

void TooltipLayer::layout(UiContext& ctx) {
    const Metrics& m = ctx.m();
    const float tw = ctx.text->measure(gfx::Font::Regular, m.fontSmall, text_);
    width_ = std::min(tw + m.padding * 3, 240 * m.scale);
    height_ = 18 * m.scale;
}

void TooltipLayer::paint(UiContext& ctx, gfx::DrawList& dl) {
    if (!shown_ || text_.empty()) return;
    const Metrics& m = ctx.m();
    const Palette& p = ctx.pal();
    const RectF r{0, 0, width_, height_};
    dl.shadow(r.translated({0, 2 * m.scale}), p.shadow, m.rowRadius, 6 * m.scale);
    dl.rect(r, p.sliderBg, m.rowRadius, p.moduleHoverBorder, m.border);
    drawText(ctx, dl, gfx::Font::Regular, m.fontSmall, r.inset(m.padding * 1.5f, 0), text_, p.textPrimary);
}

// ---------------------------------------------------------------- ClickGui

ClickGui::ClickGui(UiContext& ctx, Animator& animator, app::ModuleRegistry& registry, app::ConfigStore* config,
                   app::GuiState& state)
    : ctx_(ctx), animator_(animator), search_(animator), tooltip_(animator) {
    animator_.setClock(&ctx_.now);
    frameLayers_.reserve(app::kCategoryCount + 3);
    WidgetBuildBudget budget;
    budget.remaining -= 1;  // Search field, constructed with the search layer.
    for (size_t i = 0; i < app::kCategoryCount; ++i) {
        const auto cat = static_cast<app::Category>(i);
        panels_.push_back(std::make_unique<CategoryPanel>(animator, config, registry, cat, state.columns[i], budget));
        zOrder_.push_back(panels_.back().get());
    }
    basePos_.resize(panels_.size());
    openAnim_.bind(animator, guiInv_, false, 17.0f);
    search_.onChanged = [this](const std::string& q) {
        for (auto& p : panels_) p->setFilter(q);
        frameRequested_ = true;
    };
    if (budget.limited && ctx_.notify)
        ctx_.notify("ClickGUI catalog limit", "Some controls were omitted because the catalog exceeded its limits.");
}

ClickGui::~ClickGui() {
    cancelInteractions();
    animator_.setClock(nullptr);
}

float ClickGui::fitScale(float viewportWidth) {
    const float n = static_cast<float>(app::kCategoryCount);
    const float total = n * kBaseColumnWidth + (n - 1) * kBaseColumnSpacing + 24.0f;  // + side margins
    return viewportWidth / total;
}

float ClickGui::finalScale(Vec2 viewport, float dpiScale, float user, bool* limited) {
    const float wanted = std::max(dpiScale, viewport.y / 1080.0f) * user;
    const float fit = viewport.x > 0 ? fitScale(viewport.x) : wanted;
    const float quantized = std::clamp(std::round(std::min(wanted, fit) * 20.0f) / 20.0f, 0.5f, 4.0f);
    if (limited) {
        *limited = (wanted > fit || wanted < 0.5f || wanted > 4.0f) &&
                   std::fabs(quantized - std::round(wanted * 20.0f) / 20.0f) > 1e-3f;
    }
    return quantized;
}

void ClickGui::setViewport(float width, float height) {
    viewport_ = {width, height};
    backdrop_.size = viewport_;
    backdrop_.inv.markPaint();
    for (auto& p : panels_) p->inv.markLayout();
    search_.inv.markLayout();
    placeColumns();
    frameRequested_ = true;
}

void ClickGui::setBackdropStrength(float s) {
    if (std::fabs(s - backdrop_.strength) < 1e-3f) return;
    backdrop_.strength = s;
    backdrop_.inv.markPaint();
    frameRequested_ = true;
}

void ClickGui::placeColumns() {
    const Metrics& m = ctx_.m();
    const float n = static_cast<float>(panels_.size());
    const float total = n * m.columnWidth + (n - 1) * m.columnSpacing;
    const float x0 = std::round((viewport_.x - total) * 0.5f);
    const float reserved = m.searchBottomMargin + m.searchHeight + 10 * m.scale;
    for (size_t i = 0; i < panels_.size(); ++i) {
        CategoryPanel& p = *panels_[i];
        if (&p == dragging_) continue;  // the cursor owns a column while it is dragged
        const app::ColumnState& s = p.state();
        Vec2 pos;
        if (s.custom) pos = clampPanel(Vec2{std::round(s.x * m.scale), std::round(s.y * m.scale)}, p);
        else pos = {x0 + static_cast<float>(i) * (m.columnWidth + m.columnSpacing), std::round(m.topMargin)};
        basePos_[i] = pos;
        p.setMaxHeight(std::max(m.headerHeight * 3, viewport_.y - pos.y - reserved));
    }
}

Vec2 ClickGui::clampPanel(Vec2 pos, const CategoryPanel& p) const {
    const Metrics& m = ctx_.m();
    const float w = m.columnWidth;
    pos.x = std::clamp(pos.x, -w + 40 * m.scale, std::max(0.0f, viewport_.x - 40 * m.scale));
    pos.y = std::clamp(pos.y, 0.0f, std::max(0.0f, viewport_.y - m.headerHeight));
    (void)p;
    return pos;
}

void ClickGui::open() {
    if (open_) return;
    open_ = true;
    closeRequested_ = false;
    openAnim_.setTarget(1.0f);
    frameRequested_ = true;
}

void ClickGui::close() {
    if (!open_) return;
    clearInteractions(false);
    open_ = false;
    openAnim_.setTarget(0.0f);
    frameRequested_ = true;
}

void ClickGui::cancelInteractions() {
    clearInteractions(true);
}

void ClickGui::clearInteractions(bool discardEdits) {
    if (discardEdits) {
        ctx_.cancelFocus();
        for (const auto& panel : panels_)
            for (const auto& row : panel->rows())
                for (const auto& setting : row->settings()) setting->discardDraft();
    }
    else ctx_.setFocus(nullptr);  // User close follows ordinary blur.
    if (ctx_.captured) ctx_.cancelCapture();
    if (dragging_) endColumnDrag();  // A dragged column stays where it was dropped.
    mouseDown_ = false;
    activeKeys_.reset();
    activeButtons_.reset();
    setHovered(nullptr);
    tooltip_.hide();
    ctx_.cancelRepaint(tooltip_.inv);
    frameRequested_ = true;
}

bool ClickGui::reachable(const Widget* w) const {
    if (!w) return false;
    if (w == search_.field()) return true;
    for (const auto& p : panels_)
        if (p->reaches(w)) return true;
    return false;
}

void ClickGui::validateInteraction() {
    if (ctx_.captured && !reachable(ctx_.captured)) ctx_.cancelCapture();
    if (ctx_.focused && !reachable(ctx_.focused)) ctx_.setFocus(nullptr);
    if (ctx_.hovered && !reachable(ctx_.hovered)) setHovered(nullptr);
}

void ClickGui::update() {
    validateInteraction();
    // Tooltips appear after a short, stable hover.
    Widget* h = ctx_.hovered;
    const bool want = open_ && ctx_.tooltipsEnabled && h && !mouseDown_ && !interactionActive() &&
                      !h->tooltip().empty() && ctx_.now - hoverSince_ >= kTooltipDelay;
    if (want && !tooltip_.shown()) {
        tooltip_.show(h->tooltip());
        const float s = ctx_.m().scale;
        tooltip_.offset = {std::round(ctx_.mouse.x + 12 * s), std::round(ctx_.mouse.y + 16 * s)};
    } else if (!want && tooltip_.shown()) {
        tooltip_.hide();
    }
}

void ClickGui::updateOffsets() {
    const float o = openAnim_.value();
    const float slide = std::round((1.0f - easeOut(o)) * -8.0f * ctx_.m().scale);
    backdrop_.opacity = o;
    for (CategoryPanel* p : zOrder_) {
        const size_t i = static_cast<size_t>(p->category());
        p->offset = {basePos_[i].x, basePos_[i].y + slide};
        p->opacity = o;
    }
    const Metrics& m = ctx_.m();
    search_.offset = {std::round((viewport_.x - m.searchWidth) * 0.5f),
                      std::round(viewport_.y - m.searchBottomMargin - m.searchHeight - slide)};
    search_.opacity = o;
}

void ClickGui::appendLayers(std::vector<Layer*>& out) {
    if (!visible()) return;
    updateOffsets();
    out.push_back(&backdrop_);
    for (CategoryPanel* p : zOrder_) out.push_back(p);
    out.push_back(&search_);
    if (tooltip_.shown()) {
        // Keep the tooltip inside the viewport.
        const RectF b = tooltip_.localBounds();
        tooltip_.offset.x = std::min(tooltip_.offset.x, viewport_.x - b.w - 4);
        tooltip_.offset.y = std::min(tooltip_.offset.y, viewport_.y - b.h - 4);
        tooltip_.opacity = openAnim_.value();
        out.push_back(&tooltip_);
    }
}

ClickGui::Frame ClickGui::buildFrame(double now) {
    ctx_.now = now;
    animator_.advanceTo(now);
    ctx_.runTimers();
    update();
    frameLayers_.clear();
    appendLayers(frameLayers_);
    for (Layer* layer : frameLayers_) layer->refresh(ctx_);
    double next = ctx_.runTimers();
    const bool animating = animator_.active() != 0 && animator_.speed() > 0.0f;
    const bool dirty = std::any_of(frameLayers_.begin(), frameLayers_.end(), [](const Layer* layer) {
        return layer->inv.layout || layer->inv.paint;
    });
    if (visible() && (animating || dirty)) next = now == 0 ? std::numeric_limits<double>::min() : now;
    return {frameLayers_, next, visible()};
}

uint8_t ClickGui::routeInput(const motchi_rt_input_event& event, std::optional<Vec2> pixels, double now) {
    constexpr uint8_t pass = MOTCHI_RT_DISPOSITION_PASS;
    constexpr uint8_t consumed = MOTCHI_RT_DISPOSITION_CONSUMED;
    if (!open_ && event.kind != MOTCHI_RT_INPUT_KEY && event.kind != MOTCHI_RT_INPUT_MOUSE_BUTTON) return pass;
    ctx_.now = now;
    const uint16_t mods = modifiersFromRuntime(event.modifiers);
    switch (event.kind) {
        case MOTCHI_RT_INPUT_CANCEL:
            cancelInteractions();
            return consumed;
        case MOTCHI_RT_INPUT_MOUSE_MOVE:
            if (!pixels) return pass;
            mouseMove(*pixels);
            return consumed;
        case MOTCHI_RT_INPUT_MOUSE_BUTTON: {
            if (event.code < 1 || event.code > MOTCHI_RT_MAX_MOUSE_BUTTON ||
                (event.value != 0 && event.value != 1)) return pass;
            const size_t code = event.code;
            // Translate Runtime ordinals to A's UI-side button enum.
            constexpr MouseButton buttons[] = {MouseButton::Left, MouseButton::Right, MouseButton::Middle,
                                                MouseButton::X1, MouseButton::X2};
            if (event.value == 0) {
                if (!ownedButtons_[code]) return pass;
                ownedButtons_.reset(code);
                if (activeButtons_[code]) {
                    activeButtons_.reset(code);
                    mouseButton(buttons[code - 1], false, pixels.value_or(ctx_.mouse), mods);
                    mouseDown_ = activeButtons_.any();
                }
                return consumed;
            }
            if (ownedButtons_[code]) return consumed;
            if (!open_ || !pixels) return pass;
            ownedButtons_.set(code);
            activeButtons_.set(code);
            mouseButton(buttons[code - 1], true, *pixels, mods);
            mouseDown_ = activeButtons_.any();
            return consumed;
        }
        case MOTCHI_RT_INPUT_WHEEL:
            if (event.code > 1) return pass;
            scroll({static_cast<float>(event.value) / 120.0f, pixels});
            return consumed;
        case MOTCHI_RT_INPUT_TEXT:
            if (!utf::isValidScalar(event.code) || event.code < 0x20 || event.code == 0x7F) return pass;
            character(event.code);
            return consumed;
        case MOTCHI_RT_INPUT_KEY: {
            const uint32_t scan = event.code;
            const bool extended = (scan & 0xFFFFFF80u) == 0xE000;
            if (!(scan & 0x7Fu) || (!extended && scan >= 0x80) || event.value < 0 || event.value > 2) return pass;
            const size_t index = (scan & 0x7F) + (extended ? 128u : 0u);
            if (event.value == 0) {
                if (!ownedKeys_[index]) return pass;
                ownedKeys_.reset(index);
                activeKeys_.reset(index);
                return consumed;
            }
            const int id = keyFromSet1(scan);
            if (event.value == 2) {
                if (!ownedKeys_[index]) return pass;
                if (activeKeys_[index] && ctx_.focused && id != keys::Escape) key({id, mods, true});
                return consumed;
            }
            if (ownedKeys_[index]) return consumed;
            if (!open_) return pass;
            if (!wantsKeys() && id != keys::Escape && (id == 0 || id != closeKey_) &&
                !(id == keys::F && (mods & ui::mods::Ctrl))) return pass;
            ownedKeys_.set(index);
            activeKeys_.set(index);
            key({id, mods});
            return consumed;
        }
        default:
            return pass;
    }
}

bool ClickGui::takeFrameRequest() { return std::exchange(frameRequested_, false); }
bool ClickGui::takeCloseRequest() { return std::exchange(closeRequested_, false); }
bool ClickGui::takeStateDirty() { return std::exchange(stateDirty_, false); }

void ClickGui::resetLayout() {
    if (dragging_) endColumnDrag();
    for (auto& p : panels_) {
        p->state().custom = false;
        if (p->state().collapsed) p->toggleCollapsed();
    }
    placeColumns();
    stateDirty_ = true;
    frameRequested_ = true;
}

void ClickGui::invalidateAll() {
    for (auto& p : panels_) p->inv.markLayout();
    search_.inv.markLayout();
    frameRequested_ = true;
}

void ClickGui::onSettingChanged(const app::Module* module) {
    if (!module) {
        invalidateAll();  // many modules changed (preset or config load)
        return;
    }
    // Only the column that shows this module; layout only if visibility may have changed.
    panel(module->category())->moduleChanged(*module);
    frameRequested_ = true;
}

ClickGui::Hit ClickGui::hitAt(Vec2 p) {
    updateOffsets();
    Hit h;
    if (search_.bounds().contains(p)) {
        h.layer = &search_;
        h.local = p - search_.offset;
        h.widget = search_.hitTest(h.local);
        return h;
    }
    for (auto it = zOrder_.rbegin(); it != zOrder_.rend(); ++it) {
        CategoryPanel* panel = *it;
        if (!panel->bounds().contains(p)) continue;
        h.layer = panel;
        h.panel = panel;
        h.local = p - panel->offset;
        h.widget = panel->hitTest(h.local);
        return h;
    }
    return h;
}

void ClickGui::setHovered(Widget* w) {
    if (ctx_.hovered == w) return;
    if (ctx_.hovered) ctx_.hovered->onHover(ctx_, false);
    ctx_.hovered = w;
    hoverSince_ = ctx_.now;
    tooltip_.hide();
    ctx_.cancelRepaint(tooltip_.inv);
    if (w) {
        w->onHover(ctx_, true);
        if (ctx_.tooltipsEnabled && !w->tooltip().empty()) ctx_.repaintAt(ctx_.now + kTooltipDelay, tooltip_.inv);
    }
}

void ClickGui::bringToFront(CategoryPanel* p) {
    auto it = std::find(zOrder_.begin(), zOrder_.end(), p);
    if (it == zOrder_.end() || it + 1 == zOrder_.end()) return;
    zOrder_.erase(it);
    zOrder_.push_back(p);
    frameRequested_ = true;
}

void ClickGui::endColumnDrag() {
    if (!dragging_) return;
    const size_t i = static_cast<size_t>(dragging_->category());
    app::ColumnState& s = dragging_->state();
    const Metrics& m = ctx_.m();
    s.custom = true;
    s.x = basePos_[i].x / m.scale;
    s.y = basePos_[i].y / m.scale;
    dragging_->setMaxHeight(
        std::max(m.headerHeight * 3, viewport_.y - basePos_[i].y - m.searchBottomMargin - m.searchHeight - 10 * m.scale));
    dragging_ = nullptr;
    stateDirty_ = true;
}

void ClickGui::mouseMove(Vec2 p) {
    ctx_.mouse = p;
    if (!open_) return;
    if (dragging_) {
        const size_t i = static_cast<size_t>(dragging_->category());
        const Vec2 pos = clampPanel(p - dragGrab_, *dragging_);
        if (!(pos == basePos_[i])) {
            basePos_[i] = pos;
            frameRequested_ = true;  // offset-only change: no relayout, no repaint
        }
        return;
    }
    if (ctx_.captured) {
        const Vec2 local = ctx_.captureLayer ? p - ctx_.captureLayer->offset : p;
        ctx_.captured->onMouseDrag(ctx_, local);
        return;
    }
    const Hit h = hitAt(p);
    setHovered(h.widget);
    if (h.widget) h.widget->onMouseMove(ctx_, h.local);
}

void ClickGui::mouseButton(MouseButton b, bool down, Vec2 p, uint16_t mods) {
    ctx_.mouse = p;
    if (!open_) return;
    if (!down) {
        // Only the button that started an interaction ends it.
        if (dragging_ && b == MouseButton::Left) endColumnDrag();
        if (ctx_.captured && b == ctx_.captureButton) {
            Widget* w = ctx_.captured;
            const Vec2 local = ctx_.captureLayer ? p - ctx_.captureLayer->offset : p;
            ctx_.captured = nullptr;
            ctx_.captureLayer = nullptr;
            w->onMouseUp(ctx_, MouseEvent{local, b, mods});  // may commit a value that relayouts the GUI
        }
        mouseDown_ = false;
        if (!interactionActive()) mouseMove(p);
        validateInteraction();
        return;
    }

    if (interactionActive()) return;  // another button owns the pointer until it is released
    mouseDown_ = true;
    tooltip_.hide();
    const Hit h = hitAt(p);
    if (ctx_.focused && ctx_.focused != h.widget) ctx_.setFocus(nullptr);
    if (h.panel) {
        bringToFront(h.panel);
        if (h.panel->inHeader(h.local)) {
            if (b == MouseButton::Right || (b == MouseButton::Left && h.panel->inCollapseButton(h.local))) {
                h.panel->toggleCollapsed();
                stateDirty_ = true;
                validateInteraction();
            } else if (b == MouseButton::Left) {
                dragging_ = h.panel;
                dragGrab_ = p - basePos_[static_cast<size_t>(h.panel->category())];
            }
            return;
        }
    }
    if (h.widget) {
        const MouseEvent e{h.local, b, mods};
        h.widget->onMouseDown(ctx_, e);
        // Captures are relative to the layer that was hit.
        if (ctx_.captured && !ctx_.captureLayer) ctx_.captureLayer = h.layer;
    }
    validateInteraction();  // the click may have collapsed the container of the focused widget
}

void ClickGui::scroll(const WheelEvent& event) {
    if (!open_ || interactionActive()) return;
    const Hit h = hitAt(event.pos.value_or(ctx_.mouse));
    if (h.panel && h.panel->scrollBy(event.detents)) setHovered(nullptr);
}

void ClickGui::key(const KeyEvent& e) {
    if (!open_) return;
    if (ctx_.focused && ctx_.focused->onKey(ctx_, e)) {
        validateInteraction();
        return;
    }
    if (e.key == keys::Escape) {
        closeRequested_ = true;
        return;
    }
    if (closeKey_ != 0 && e.key == closeKey_ && !ctx_.focused) {
        closeRequested_ = true;  // the fixed open key toggles the GUI
        return;
    }
    if (e.ctrl() && e.key == keys::F) ctx_.setFocus(search_.field());
}

void ClickGui::character(uint32_t cp) {
    if (!open_ || cp < 0x20 || cp == 0x7F) return;
    if (ctx_.focused) {
        ctx_.focused->onChar(ctx_, cp);
        return;
    }
    // Typing anywhere starts a search.
    ctx_.setFocus(search_.field());
    search_.field()->onChar(ctx_, cp);
}

}  // namespace motchi::clickgui
