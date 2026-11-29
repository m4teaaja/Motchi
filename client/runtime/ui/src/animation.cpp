// Reference A: native/src/ui/animation.cpp (SHA-256 07f3ff3f2dd51f623edbc146fdb4060efdc9905135d051447439f7f64282143a).
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md.
#include "motchi/ui/animation.h"

#include <algorithm>
#include <cmath>

namespace motchi::ui {

Anim::~Anim() { unlink(); }

void Anim::bind(Animator& animator, Invalidation& inv, bool affectsLayout, float speed) {
    unlink();
    owner_ = &animator;
    inv_ = &inv;
    layout_ = affectsLayout;
    speed_ = speed;
}

void Anim::setTarget(float target) {
    if (target == target_ && (linked_ || value_ == target)) return;
    target_ = target;
    if (!owner_ || owner_->speed() <= 0.0f) {
        snap(target);
        return;
    }
    if (value_ != target_) link();
}

void Anim::snap(float value) {
    unlink();
    if (value_ != value && inv_) layout_ ? inv_->markLayout() : inv_->markPaint();
    value_ = target_ = value;
}

void Anim::link() {
    if (linked_ || !owner_) return;
    if (owner_->count_ == 0) owner_->onFirstLinked();
    next_ = owner_->head_;
    prev_ = nullptr;
    if (next_) next_->prev_ = this;
    owner_->head_ = this;
    ++owner_->count_;
    linked_ = true;
}

void Anim::unlink() {
    if (!linked_ || !owner_) return;
    if (prev_) prev_->next_ = next_;
    else owner_->head_ = next_;
    if (next_) next_->prev_ = prev_;
    prev_ = next_ = nullptr;
    --owner_->count_;
    linked_ = false;
}

Animator::~Animator() {
    for (Anim* a = head_; a;) {
        Anim* n = a->next_;
        a->linked_ = false;
        a->prev_ = a->next_ = nullptr;
        a->owner_ = nullptr;
        a = n;
    }
    head_ = nullptr;
    count_ = 0;
}

void Animator::onFirstLinked() {
    // The animator was idle: time starts now (when the triggering event happened), not at the
    // last frame, which may have been minutes ago.
    if (clock_) last_ = *clock_;
}

void Animator::setSpeed(float s) {
    if (speed_ <= 0.0f && s > 0.0f && clock_) last_ = *clock_;
    speed_ = s;
}

float Animator::advanceTo(double now) {
    float dt = last_ < 0 ? 0.0f : static_cast<float>(now - last_);
    last_ = now;
    if (!head_) return 0.0f;
    dt = std::clamp(dt, 0.0f, kMaxStep);
    tick(dt);
    return dt;
}

void Animator::tick(float dt) {
    if (!head_ || speed_ <= 0.0f) return;
    dt = std::clamp(dt, 0.0f, kMaxStep);
    for (Anim* a = head_; a;) {
        Anim* next = a->next_;
        const float k = 1.0f - std::exp(-a->speed_ * speed_ * dt);
        a->value_ += (a->target_ - a->value_) * k;
        if (std::fabs(a->target_ - a->value_) < 0.0015f) {
            a->value_ = a->target_;
            a->unlink();
        }
        if (a->inv_) a->layout_ ? a->inv_->markLayout() : a->inv_->markPaint();
        a = next;
    }
}

}  // namespace motchi::ui
