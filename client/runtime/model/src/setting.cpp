// Provenance: reference A native/src/app/setting.cpp (SHA-256 18d437490f197c1a90eb2b4dd7a20b5e0a40a9da6711beba411b3cf8a22356b3),
// adapted: include paths, constructor normalisation, ID validation, strict UTF-8 text, guarded numeric
// conversion on load. Value semantics (quantisation, clamps, ordering) are unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/model/setting.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

#include "motchi/core/utf8.h"
#include "motchi/model/ids.h"
#include "motchi/model/module_registry.h"

namespace motchi::app {
namespace {

double quantize(double v, double min, double max, double step) {
    if (!std::isfinite(v)) v = min;
    v = std::clamp(v, min, max);
    if (step > 0) v = min + std::round((v - min) / step) * step;
    v = std::round(v * 1e6) / 1e6;  // drop binary noise (0.1 * 73 = 7.300000000000001)
    return std::clamp(v, min, max);
}

std::string formatNumber(double v, int decimals, const std::string& unit) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", std::clamp(decimals, 0, 6), v);
    return unit.empty() ? std::string(buf) : std::string(buf) + unit;
}

// Bounds a hostile or careless constructor argument pair so quantize()'s std::clamp precondition holds.
void normalizeBounds(double& min, double& max, double& step, int& decimals) {
    if (!std::isfinite(min)) min = 0.0;
    if (!std::isfinite(max)) max = min;
    if (min > max) std::swap(min, max);
    if (!std::isfinite(step) || step < 0.0) step = 0.0;
    decimals = std::clamp(decimals, 0, 6);
}

}  // namespace

namespace detail {

void addChild(std::vector<std::unique_ptr<Setting>>& list, std::unique_ptr<Setting> child) {
    if (!child || !isValidId(child->id())) throw std::invalid_argument("invalid setting ID");
    for (const auto& s : list)
        if (s->id() == child->id()) throw std::invalid_argument("duplicate setting ID: " + child->id());
    list.push_back(std::move(child));
}

}  // namespace detail

void Setting::changed() {
    if (registry_) registry_->notifyChanged(owner_, this);
}

void BoolSetting::set(bool v) {
    if (v == value_) return;
    value_ = v;
    changed();
}

NumberSetting::NumberSetting(std::string id, std::string name, std::string desc, double def, double min, double max,
                             double step, int decimals, std::string unit)
    : Setting(SettingKind::Number, std::move(id), std::move(name), std::move(desc)),
      value_(0),
      def_(0),
      min_(min),
      max_(max),
      step_(step),
      decimals_(decimals),
      unit_(std::move(unit)) {
    normalizeBounds(min_, max_, step_, decimals_);
    def_ = value_ = app::quantize(def, min_, max_, step_);
}

void NumberSetting::set(double v) {
    v = quantize(v);
    if (v == value_) return;
    value_ = v;
    changed();
}

double NumberSetting::quantize(double v) const { return app::quantize(v, min_, max_, step_); }

std::string NumberSetting::format(double v) const {
    return formatter_ ? formatter_(v) : formatNumber(v, decimals_, unit_);
}

RangeSetting::RangeSetting(std::string id, std::string name, std::string desc, double lo, double hi, double min,
                           double max, double step, int decimals, std::string unit)
    : Setting(SettingKind::Range, std::move(id), std::move(name), std::move(desc)),
      lo_(0),
      hi_(0),
      defLo_(0),
      defHi_(0),
      min_(min),
      max_(max),
      step_(step),
      decimals_(decimals),
      unit_(std::move(unit)) {
    normalizeBounds(min_, max_, step_, decimals_);
    lo = app::quantize(lo, min_, max_, step_);
    hi = app::quantize(hi, min_, max_, step_);
    if (lo > hi) std::swap(lo, hi);
    lo_ = defLo_ = lo;
    hi_ = defHi_ = hi;
}

void RangeSetting::set(double lo, double hi) {
    lo = quantize(lo, min_, max_, step_);
    hi = quantize(hi, min_, max_, step_);
    if (lo > hi) std::swap(lo, hi);
    if (lo == lo_ && hi == hi_) return;
    lo_ = lo;
    hi_ = hi;
    changed();
}

std::string RangeSetting::format(double v) const { return formatNumber(v, decimals_, unit_); }

json::Value RangeSetting::save() const {
    json::Value a = json::Value::array();
    a.push(lo_);
    a.push(hi_);
    return a;
}

void RangeSetting::load(const json::Value& v) {
    const auto& items = v.items();
    if (items.size() == 2) set(items[0].asNumber(defLo_), items[1].asNumber(defHi_));
    else reset();
}

ChoiceSetting::ChoiceSetting(std::string id, std::string name, std::string desc, std::vector<std::string> options,
                             size_t def)
    : Setting(SettingKind::Choice, std::move(id), std::move(name), std::move(desc)),
      options_(std::move(options)),
      index_(0),
      def_(0) {
    if (options_.empty()) options_.push_back("None");
    def_ = index_ = std::min(def, options_.size() - 1);
}

void ChoiceSetting::set(size_t i) {
    i = std::min(i, options_.size() - 1);
    if (i == index_) return;
    index_ = i;
    changed();
}

void ChoiceSetting::setOptions(std::vector<std::string> options) {
    const std::string cur = options_[index_];
    options_ = std::move(options);
    if (options_.empty()) options_.push_back("None");
    auto it = std::find(options_.begin(), options_.end(), cur);
    index_ = it != options_.end() ? static_cast<size_t>(it - options_.begin()) : 0;
    def_ = std::min(def_, options_.size() - 1);
    changed();
}

void ChoiceSetting::load(const json::Value& v) {
    const auto& s = v.asString();
    auto it = std::find(options_.begin(), options_.end(), s);
    set(it != options_.end() ? static_cast<size_t>(it - options_.begin()) : def_);
}

MultiChoiceSetting::MultiChoiceSetting(std::string id, std::string name, std::string desc,
                                       std::vector<std::string> options, uint64_t defMask)
    : Setting(SettingKind::MultiChoice, std::move(id), std::move(name), std::move(desc)),
      options_(std::move(options)),
      mask_(0),
      def_(0) {
    if (options_.size() > kMaxOptions) options_.resize(kMaxOptions);
    mask_ = def_ = defMask & validBits();
}

uint64_t MultiChoiceSetting::validBits() const {
    return options_.size() >= kMaxOptions ? ~uint64_t{0} : ((uint64_t{1} << options_.size()) - 1);
}

void MultiChoiceSetting::toggle(size_t i) {
    if (i >= options_.size() || i >= kMaxOptions) return;
    mask_ ^= (uint64_t{1} << i);
    changed();
}

void MultiChoiceSetting::setMask(uint64_t m) {
    m &= validBits();
    if (m == mask_) return;
    mask_ = m;
    changed();
}

std::string MultiChoiceSetting::summary() const {
    size_t n = 0;
    std::string first;
    for (size_t i = 0; i < options_.size() && i < kMaxOptions; ++i) {
        if (!selected(i)) continue;
        if (n++ == 0) first = options_[i];
    }
    if (n == 0) return "None";
    if (n == 1) return first;
    if (n == options_.size()) return "All";
    return std::to_string(n) + " selected";
}

json::Value MultiChoiceSetting::save() const {
    json::Value a = json::Value::array();
    for (size_t i = 0; i < options_.size() && i < kMaxOptions; ++i)
        if (selected(i)) a.push(options_[i]);
    return a;
}

void MultiChoiceSetting::load(const json::Value& v) {
    if (!v.isArray()) {
        reset();
        return;
    }
    uint64_t m = 0;
    for (const auto& item : v.items()) {
        auto it = std::find(options_.begin(), options_.end(), item.asString());
        if (it != options_.end()) m |= uint64_t{1} << static_cast<size_t>(it - options_.begin());
    }
    setMask(m);
}

void ColorSetting::set(Color c) {
    if (!alpha_) c.a = 255;
    if (c == value_) return;
    value_ = c;
    changed();
}

void ColorSetting::load(const json::Value& v) {
    if (auto c = parseHex(v.asString())) set(*c);
    else reset();
}

void KeybindSetting::set(int key) {
    key = normalize(key);
    if (key == key_) return;
    key_ = key;
    changed();
}

void KeybindSetting::load(const json::Value& v) {
    const double d = v.asNumber(static_cast<double>(def_));
    // Range-check before the integral conversion: out-of-range doubles must not reach static_cast<int>.
    if (!(d >= 0.0 && d < static_cast<double>(kMaxKey)) || d != std::floor(d)) {
        reset();
        return;
    }
    set(static_cast<int>(d));
}

TextSetting::TextSetting(std::string id, std::string name, std::string desc, std::string def, size_t maxLength,
                         std::string placeholder)
    : Setting(SettingKind::Text, std::move(id), std::move(name), std::move(desc)),
      maxLength_(std::min(maxLength, kMaxLengthCap)),
      placeholder_(std::move(placeholder)) {
    def_ = utf::isValid(def) ? clamp(std::move(def), maxLength_) : std::string{};
    value_ = def_;
}

std::string TextSetting::clamp(std::string v, size_t maxLength) {
    // Clamp by code points without splitting a UTF-8 sequence.
    size_t i = 0, count = 0;
    while (i < v.size() && count < maxLength) {
        i = utf::nextBoundary(v, i);
        ++count;
    }
    v.resize(i);
    return v;
}

void TextSetting::set(std::string v) {
    if (!utf::isValid(v)) return;
    v = clamp(std::move(v), maxLength_);
    if (v == value_) return;
    value_ = std::move(v);
    changed();
}

void TextSetting::load(const json::Value& v) {
    if (v.isString() && utf::isValid(v.asString())) set(v.asString());
    else reset();
}

void GroupSetting::attach(ModuleRegistry* registry, Module* owner) {
    Setting::attach(registry, owner);
    for (auto& c : children_) c->attach(registry, owner);
}

json::Value GroupSetting::save() const {
    json::Value o = json::Value::object();
    for (const auto& c : children_) {
        json::Value v = c->save();
        if (v.type() != json::Value::Type::Null) o.set(c->id(), std::move(v));
    }
    return o;
}

void GroupSetting::load(const json::Value& v) {
    for (auto& c : children_) {
        if (const json::Value* cv = v.find(c->id())) c->load(*cv);
        else c->reset();
    }
}

void GroupSetting::reset() {
    for (auto& c : children_) c->reset();
}

}  // namespace motchi::app
