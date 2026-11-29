// Provenance: reference A native/src/app/setting.h (SHA-256 d7fa5819b759045edd1a5b7e6d3cdd56944d7219b9d41774dbf57a720a952080),
// adapted: include paths, native ID validation on registration, constructor normalisation of ranges,
// option lists and text, strict UTF-8 text. Class names, kinds and member functions keep A's shape so
// the ClickGUI widgets bind unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
// Module settings: pure application state, no UI, no renderer. Widgets bind to these by kind.
// Thread affinity: every call is made on the single model-owner (overlay/UI) thread. Other threads receive
// immutable snapshots (json::Value) only.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "motchi/core/color.h"
#include "motchi/core/json.h"

namespace motchi::app {

class ModuleRegistry;
class Module;

enum class SettingKind : uint8_t { Bool, Number, Range, Choice, MultiChoice, Color, Keybind, Text, Group, Action, Presets };

class Setting {
public:
    Setting(SettingKind kind, std::string id, std::string name, std::string description)
        : kind_(kind), id_(std::move(id)), name_(std::move(name)), description_(std::move(description)) {}
    virtual ~Setting() = default;
    Setting(const Setting&) = delete;
    Setting& operator=(const Setting&) = delete;

    [[nodiscard]] SettingKind kind() const { return kind_; }
    [[nodiscard]] const std::string& id() const { return id_; }
    [[nodiscard]] const std::string& name() const { return name_; }
    [[nodiscard]] const std::string& description() const { return description_; }

    // Persisted settings serialise themselves; non-persistent kinds return a null value.
    // load() never throws and never leaves a value outside its validator: bad input becomes the default.
    [[nodiscard]] virtual json::Value save() const = 0;
    virtual void load(const json::Value& v) = 0;
    virtual void reset() = 0;

    [[nodiscard]] bool visible() const { return !condition_ || condition_(); }
    // Conditions may only read settings of the same module (the UI relayouts that module's
    // column when one of its settings changes).
    Setting& visibleWhen(std::function<bool()> condition) {
        condition_ = std::move(condition);
        return *this;
    }
    [[nodiscard]] bool conditional() const { return condition_ != nullptr; }

    virtual void attach(ModuleRegistry* registry, Module* owner) {
        registry_ = registry;
        owner_ = owner;
    }
    [[nodiscard]] Module* owner() const { return owner_; }

protected:
    void changed();

private:
    SettingKind kind_;
    std::string id_, name_, description_;
    std::function<bool()> condition_;
    ModuleRegistry* registry_ = nullptr;
    Module* owner_ = nullptr;
};

namespace detail {
// Adds `child` to `list`; throws std::invalid_argument when its ID is not a valid native ID or repeats a
// sibling. Registration errors are programming errors, never data errors.
void addChild(std::vector<std::unique_ptr<Setting>>& list, std::unique_ptr<Setting> child);
}  // namespace detail

class BoolSetting final : public Setting {
public:
    BoolSetting(std::string id, std::string name, std::string desc, bool def)
        : Setting(SettingKind::Bool, std::move(id), std::move(name), std::move(desc)), value_(def), def_(def) {}
    [[nodiscard]] bool value() const { return value_; }
    void set(bool v);
    [[nodiscard]] json::Value save() const override { return value_; }
    void load(const json::Value& v) override { set(v.asBool(def_)); }
    void reset() override { set(def_); }

private:
    bool value_, def_;
};

class NumberSetting final : public Setting {
public:
    NumberSetting(std::string id, std::string name, std::string desc, double def, double min, double max,
                  double step, int decimals = 1, std::string unit = {});
    [[nodiscard]] double value() const { return value_; }
    [[nodiscard]] double min() const { return min_; }
    [[nodiscard]] double max() const { return max_; }
    [[nodiscard]] double step() const { return step_; }
    [[nodiscard]] int decimals() const { return decimals_; }
    [[nodiscard]] const std::string& unit() const { return unit_; }
    void set(double v);
    [[nodiscard]] double quantize(double v) const;
    [[nodiscard]] std::string format(double v) const;
    [[nodiscard]] json::Value save() const override { return value_; }
    void load(const json::Value& v) override { set(v.asNumber(def_)); }
    void reset() override { set(def_); }

    // Sliders show a preview while dragging and apply the value on release (for settings whose
    // change moves the slider itself, e.g. the GUI scale).
    NumberSetting& commitOnRelease(bool on = true) {
        commitOnRelease_ = on;
        return *this;
    }
    [[nodiscard]] bool commitsOnRelease() const { return commitOnRelease_; }
    // Optional display text (e.g. "1.50x (1.20x)" when the effective value differs).
    void setFormatter(std::function<std::string(double)> f) { formatter_ = std::move(f); }

private:
    double value_, def_, min_, max_, step_;
    int decimals_;
    std::string unit_;
    bool commitOnRelease_ = false;
    std::function<std::string(double)> formatter_;
};

class RangeSetting final : public Setting {
public:
    RangeSetting(std::string id, std::string name, std::string desc, double lo, double hi, double min, double max,
                 double step, int decimals = 1, std::string unit = {});
    [[nodiscard]] double low() const { return lo_; }
    [[nodiscard]] double high() const { return hi_; }
    [[nodiscard]] double min() const { return min_; }
    [[nodiscard]] double max() const { return max_; }
    [[nodiscard]] double step() const { return step_; }
    [[nodiscard]] int decimals() const { return decimals_; }
    [[nodiscard]] const std::string& unit() const { return unit_; }
    void set(double lo, double hi);
    [[nodiscard]] std::string format(double v) const;
    [[nodiscard]] json::Value save() const override;
    void load(const json::Value& v) override;
    void reset() override { set(defLo_, defHi_); }

private:
    double lo_, hi_, defLo_, defHi_, min_, max_, step_;
    int decimals_;
    std::string unit_;
};

class ChoiceSetting final : public Setting {
public:
    // An empty option list becomes {"None"}; an out-of-range default selects the last option.
    ChoiceSetting(std::string id, std::string name, std::string desc, std::vector<std::string> options, size_t def);
    [[nodiscard]] const std::vector<std::string>& options() const { return options_; }
    [[nodiscard]] size_t index() const { return index_; }
    [[nodiscard]] const std::string& current() const { return options_[index_]; }
    [[nodiscard]] bool is(std::string_view option) const { return current() == option; }
    void set(size_t i);
    void setOptions(std::vector<std::string> options);  // keeps the current option when still present
    [[nodiscard]] json::Value save() const override { return current(); }
    void load(const json::Value& v) override;
    void reset() override { set(def_); }

private:
    std::vector<std::string> options_;
    size_t index_, def_;
};

class MultiChoiceSetting final : public Setting {
public:
    static constexpr size_t kMaxOptions = 64;
    // Options beyond kMaxOptions are dropped; default bits outside the options are cleared.
    MultiChoiceSetting(std::string id, std::string name, std::string desc, std::vector<std::string> options,
                       uint64_t defMask);
    [[nodiscard]] const std::vector<std::string>& options() const { return options_; }
    [[nodiscard]] bool selected(size_t i) const { return i < kMaxOptions && ((mask_ >> i) & 1u) != 0; }
    [[nodiscard]] uint64_t mask() const { return mask_; }
    void toggle(size_t i);
    void setMask(uint64_t m);
    [[nodiscard]] std::string summary() const;
    [[nodiscard]] json::Value save() const override;
    void load(const json::Value& v) override;
    void reset() override { setMask(def_); }

private:
    [[nodiscard]] uint64_t validBits() const;

    std::vector<std::string> options_;
    uint64_t mask_, def_;
};

class ColorSetting final : public Setting {
public:
    ColorSetting(std::string id, std::string name, std::string desc, Color def, bool alpha = true)
        : Setting(SettingKind::Color, std::move(id), std::move(name), std::move(desc)),
          value_(alpha ? def : Color{def.r, def.g, def.b, 255}),
          def_(value_),
          alpha_(alpha) {}
    [[nodiscard]] Color value() const { return value_; }
    [[nodiscard]] bool hasAlpha() const { return alpha_; }
    void set(Color c);
    [[nodiscard]] json::Value save() const override { return toHex(value_, alpha_); }
    void load(const json::Value& v) override;
    void reset() override { set(def_); }

private:
    Color value_, def_;
    bool alpha_;
};

class KeybindSetting final : public Setting {
public:
    // Key codes are SDL scancodes in [0, kMaxKey); 0 means unbound. Anything else is stored as 0.
    static constexpr int kMaxKey = 512;
    KeybindSetting(std::string id, std::string name, std::string desc, int def = 0)
        : Setting(SettingKind::Keybind, std::move(id), std::move(name), std::move(desc)),
          key_(normalize(def)),
          def_(key_) {}
    [[nodiscard]] int key() const { return key_; }
    void set(int key);
    [[nodiscard]] json::Value save() const override { return key_; }
    void load(const json::Value& v) override;
    void reset() override { set(def_); }

private:
    static int normalize(int key) { return (key < 0 || key >= kMaxKey) ? 0 : key; }
    int key_, def_;
};

class TextSetting final : public Setting {
public:
    static constexpr size_t kMaxLengthCap = 1024;  // code points, whatever the caller asks for
    TextSetting(std::string id, std::string name, std::string desc, std::string def, size_t maxLength = 64,
                std::string placeholder = {});
    [[nodiscard]] const std::string& value() const { return value_; }
    [[nodiscard]] size_t maxLength() const { return maxLength_; }
    [[nodiscard]] const std::string& placeholder() const { return placeholder_; }
    // Clamps to maxLength code points without splitting a UTF-8 sequence. Text that is not strict UTF-8
    // (or contains U+0000) is refused and leaves the value unchanged.
    void set(std::string v);
    [[nodiscard]] json::Value save() const override { return value_; }
    void load(const json::Value& v) override;
    void reset() override { set(def_); }

private:
    [[nodiscard]] static std::string clamp(std::string v, size_t maxLength);

    std::string value_, def_;
    size_t maxLength_;
    std::string placeholder_;
};

class GroupSetting final : public Setting {
public:
    GroupSetting(std::string id, std::string name, std::string desc, bool expanded = false)
        : Setting(SettingKind::Group, std::move(id), std::move(name), std::move(desc)), expanded_(expanded) {}
    template <class T, class... A>
    T& add(A&&... args) {
        auto s = std::make_unique<T>(std::forward<A>(args)...);
        T& ref = *s;
        detail::addChild(children_, std::move(s));
        return ref;
    }
    [[nodiscard]] const std::vector<std::unique_ptr<Setting>>& children() const { return children_; }
    [[nodiscard]] bool expandedByDefault() const { return expanded_; }
    void attach(ModuleRegistry* registry, Module* owner) override;
    [[nodiscard]] json::Value save() const override;
    void load(const json::Value& v) override;
    void reset() override;

private:
    std::vector<std::unique_ptr<Setting>> children_;
    bool expanded_;
};

// A button; not persisted.
class ActionSetting final : public Setting {
public:
    ActionSetting(std::string id, std::string name, std::string desc, std::function<void()> action)
        : Setting(SettingKind::Action, std::move(id), std::move(name), std::move(desc)), action_(std::move(action)) {}
    void run() const {
        if (action_) action_();
    }
    [[nodiscard]] json::Value save() const override { return nullptr; }
    void load(const json::Value&) override {}
    void reset() override {}

private:
    std::function<void()> action_;
};

// Placeholder that the UI renders as preset management controls; not persisted.
class PresetsSetting final : public Setting {
public:
    PresetsSetting(std::string id, std::string name, std::string desc)
        : Setting(SettingKind::Presets, std::move(id), std::move(name), std::move(desc)) {}
    [[nodiscard]] json::Value save() const override { return nullptr; }
    void load(const json::Value&) override {}
    void reset() override {}
};

}  // namespace motchi::app
