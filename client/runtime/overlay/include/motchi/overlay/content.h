// Content-provider seam between the overlay (S02) and what it draws: S01's ClickGUI, S03's FPS Display and the
// notification toasts, composed by S04. Independently authored (S02); the per-frame layer protocol (cached
// draw lists emitted with an offset and opacity, union of visible bounds as the HUD region, full viewport while
// the GUI is open, up to three refresh passes when the glyph atlas is reset, stale layers skipped and
// redrawn next frame) follows reference A OverlayHost::renderFrame.
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <type_traits>

#include "motchi/core/geometry.h"
#include "motchi/gfx/draw_list.h"
#include "motchi/gfx/text_system.h"
#include "motchi/overlay/surface_state.h"

namespace motchi::overlay {

// Immutable facts of the frame being built. Coordinates are mapped once per frame from this snapshot.
struct FrameContext {
    const SurfaceSnapshot* surface = nullptr;  // generation the frame is built for
    Vec2 viewport;                             // physical client size (mapping authority)
    float dpiScale = 1;                        // dpi / 96
    double now = 0;                            // monotonic seconds (motchi::core::Clock::seconds)
    uint64_t frameIndex = 0;                   // overlay frames presented before this one
    gfx::TextSystem* text = nullptr;           // the overlay's text system (render thread only)
};

// Collects the draw lists of one frame. Fixed capacity: never allocates.
class ContentSink {
public:
    static constexpr size_t kMaxEntries = 64;
    struct Entry {
        const gfx::DrawList* list = nullptr;
        RectF bounds;                 // viewport pixels covered by the list after `offset`
        Vec2 offset;
        float opacity = 1;
        uint32_t atlasGeneration = 0;  // text generation the glyph geometry was built for; 0: no glyphs
    };

    // `list` is borrowed: it must stay unchanged until the next build() call on the render thread. Returns
    // false (and counts a drop) when the sink is full.
    bool add(const gfx::DrawList& list, const RectF& bounds, Vec2 offset = {}, float opacity = 1.0f,
             uint32_t atlasGeneration = 0) {
        if (count_ >= kMaxEntries) {
            ++dropped_;
            return false;
        }
        entries_[count_++] = Entry{&list, bounds, offset, opacity, atlasGeneration};
        return true;
    }
    // Draw over the whole client area this frame (A: the Click GUI is open).
    void requestFullViewport() { fullViewport_ = true; }

    [[nodiscard]] size_t size() const { return count_; }
    [[nodiscard]] const Entry& at(size_t i) const { return entries_[i]; }
    [[nodiscard]] bool fullViewport() const { return fullViewport_; }
    [[nodiscard]] uint64_t dropped() const { return dropped_; }
    void clear() {
        count_ = 0;
        fullViewport_ = false;
    }

private:
    std::array<Entry, kMaxEntries> entries_{};
    size_t count_ = 0;
    bool fullViewport_ = false;
    uint64_t dropped_ = 0;
};

struct ContentStatus {
    // Monotonic time (seconds) at which the provider needs another frame without a new invalidation
    // (running animation, toast progress, expiring state). 0: nothing scheduled. A value <= now asks for the
    // next frame the frame-rate limit allows.
    double nextFrameAt = 0;
};

// Implemented by the composition owner (S04) around S01/S03 content. Every method runs on the overlay's
// render thread, never concurrently and never re-entrantly. None may block on the dispatch thread, the
// network or the disk, and none may call back into the Overlay except invalidate().
//
// Lifetime: the provider must outlive the overlay's quiescence (Overlay::pollStop() == OK). detach() is the
// last call the overlay makes into the provider.
class ContentProvider {
public:
    virtual ~ContentProvider() = default;
    // After the device, window and text system exist and before the first build().
    virtual void attach(gfx::TextSystem& text) { (void)text; }
    // A new host surface generation was applied (size, DPI, focus, minimize). Not usable: the overlay is
    // hidden and no build() follows until it becomes usable again (A cancels drags here).
    virtual void surfaceChanged(const SurfaceSnapshot& surface) { (void)surface; }
    // Fills `sink` from the provider's immutable snapshot. May be called up to three times for one frame if
    // the glyph atlas was reset meanwhile (rebuild glyph geometry whose generation differs from
    // ctx.text->generation()). An empty sink without requestFullViewport() hides the overlay.
    virtual ContentStatus build(const FrameContext& ctx, ContentSink& sink) = 0;
    // Stop: the render loop has ended. No further call follows.
    virtual void detach() noexcept {}
};

// Latest-value cell for an immutable snapshot published by one thread (e.g. the dispatch thread) and read
// by the render thread. Bounded and allocation-free: T must be trivially copyable.
template <class T>
class LatestSnapshot {
    static_assert(std::is_trivially_copyable_v<T>, "snapshots are copied by value");

public:
    void publish(const T& value) {
        std::lock_guard lock(mutex_);
        value_ = value;
        ++version_;
    }
    // Copies the latest value; returns its version (0: nothing published yet).
    uint64_t read(T& out) const {
        std::lock_guard lock(mutex_);
        out = value_;
        return version_;
    }

private:
    mutable std::mutex mutex_;
    T value_{};
    uint64_t version_ = 0;
};

}  // namespace motchi::overlay
