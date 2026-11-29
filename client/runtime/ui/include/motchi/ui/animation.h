// Reference A: native/src/ui/animation.h (SHA-256 186c579f01e00fed56795a15617c65a2256322f11c2486cad2b23ff2d386c128).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#pragma once
// Retained animations. Only running animations are visited each frame; a finished animation
// unlinks itself, so an idle UI costs nothing.
#include <cstddef>

namespace motchi::ui {

struct Invalidation {
    bool layout = true;
    bool paint = true;
    void markPaint() { paint = true; }
    void markLayout() { layout = paint = true; }
};

class Animator;

// Exponential approach towards a target (critically damped feel, no overshoot).
class Anim {
public:
    Anim() = default;
    ~Anim();
    Anim(const Anim&) = delete;
    Anim& operator=(const Anim&) = delete;

    void bind(Animator& animator, Invalidation& inv, bool affectsLayout, float speed = 16.0f);
    void setTarget(float target);
    void snap(float value);

    [[nodiscard]] float value() const { return value_; }
    [[nodiscard]] float target() const { return target_; }
    [[nodiscard]] bool running() const { return linked_; }

private:
    friend class Animator;
    void link();
    void unlink();

    Animator* owner_ = nullptr;
    Invalidation* inv_ = nullptr;
    bool layout_ = false;
    bool linked_ = false;
    float value_ = 0, target_ = 0, speed_ = 16.0f;
    Anim* prev_ = nullptr;
    Anim* next_ = nullptr;
};

// Advances running animations. Durations are frame-rate independent: each step applies the
// exact exponential decay for the real elapsed time, so 15 FPS and 240 FPS reach the target at
// the same moment (to within one frame).
class Animator {
public:
    // Upper bound for one step; only reached during hitches (< 4 FPS), not at low frame rates.
    static constexpr float kMaxStep = 0.25f;

    Animator() = default;
    ~Animator();
    Animator(const Animator&) = delete;
    Animator& operator=(const Animator&) = delete;

    // Clock used to timestamp animations that start while the animator is idle, so the first
    // frame after a long pause does not see the pause as elapsed animation time.
    void setClock(const double* now) { clock_ = now; }
    // Advances to `now` (seconds, same clock as setClock). Returns the step that was applied.
    float advanceTo(double now);
    // Raw step (tests, fixed-rate simulation).
    void tick(float dt);
    [[nodiscard]] size_t active() const { return count_; }
    // Zero snaps new targets and leaves existing transitions at the current value.
    void setSpeed(float s);
    [[nodiscard]] float speed() const { return speed_; }

private:
    friend class Anim;
    void onFirstLinked();

    Anim* head_ = nullptr;
    size_t count_ = 0;
    float speed_ = 1.0f;
    const double* clock_ = nullptr;
    double last_ = -1;  // time of the previous step (-1: never stepped)
};

// Smoothstep-style easing for values that should feel "settled" at the end.
constexpr float easeOut(float t) { return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t); }

}  // namespace motchi::ui
