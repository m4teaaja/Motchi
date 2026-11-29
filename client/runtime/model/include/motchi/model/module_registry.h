// Provenance: reference A native/src/app/module_registry.h (SHA-256 6c0318101e4a5c16ef254e77cdc37d662689aa0e1de8967b1418d1ce8e044692),
// adapted: include paths, ID validation and duplicate rejection, per-module default enabled state, HUD
// flag. Public names and semantics are otherwise unchanged.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "motchi/model/setting.h"

namespace motchi::app {

enum class Category : uint8_t { Combat, Movement, Render, Player, World, Client, Count };
constexpr size_t kCategoryCount = static_cast<size_t>(Category::Count);
const char* categoryName(Category c);
const char* categoryId(Category c);

// Module metadata + settings. Modules are inert: toggling only changes state.
class Module {
public:
    Module(std::string id, std::string name, std::string description, Category category);
    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;

    [[nodiscard]] const std::string& id() const { return id_; }
    [[nodiscard]] const std::string& name() const { return name_; }
    [[nodiscard]] const std::string& description() const { return description_; }
    [[nodiscard]] Category category() const { return category_; }
    [[nodiscard]] bool enabled() const { return enabled_; }
    void setEnabled(bool on);
    void toggle() { setEnabled(!enabled_); }
    // Client modules (GUI configuration) cannot be toggled and show no enabled state.
    [[nodiscard]] bool toggleable() const { return toggleable_; }
    Module& setToggleable(bool t) {
        toggleable_ = t;
        if (!t) enabled_ = false;
        return *this;
    }
    // A module that is on until the user turns it off (FPS Display). Applies to the initial state and to a
    // saved module record that carries no "enabled" member. Call before finalize().
    Module& setEnabledByDefault(bool on) {
        defaultEnabled_ = on;
        enabled_ = on && toggleable_;
        return *this;
    }
    [[nodiscard]] bool enabledByDefault() const { return defaultEnabled_; }
    // HUD modules draw on the overlay whether or not the Click GUI is open. The flag is metadata for the
    // overlay owner; the model draws nothing.
    Module& setHud(bool hud = true) {
        hud_ = hud;
        return *this;
    }
    [[nodiscard]] bool hud() const { return hud_; }

    // Adds a setting. Throws std::invalid_argument for an invalid or repeated setting ID.
    template <class T, class... A>
    T& add(A&&... args) {
        auto s = std::make_unique<T>(std::forward<A>(args)...);
        T& ref = *s;
        detail::addChild(settings_, std::move(s));
        return ref;
    }
    [[nodiscard]] const std::vector<std::unique_ptr<Setting>>& settings() const { return settings_; }
    // Toggleable modules get their "bind" setting in finalize(); before that there is none.
    [[nodiscard]] bool hasBind() const { return bind_ != nullptr; }
    [[nodiscard]] KeybindSetting& bind() { return *bind_; }
    [[nodiscard]] const KeybindSetting& bind() const { return *bind_; }
    [[nodiscard]] bool matches(std::string_view query) const;

    void attach(ModuleRegistry* registry);
    [[nodiscard]] json::Value save() const;
    void load(const json::Value& v);

private:
    std::string id_, name_, description_;
    Category category_;
    bool enabled_ = false;
    bool defaultEnabled_ = false;
    bool toggleable_ = true;
    bool hud_ = false;
    std::vector<std::unique_ptr<Setting>> settings_;
    KeybindSetting* bind_ = nullptr;
    ModuleRegistry* registry_ = nullptr;
};

class ModuleRegistry {
public:
    using Listener = std::function<void(Module* module, Setting* setting)>;  // setting null = enabled state

    // Throws std::invalid_argument for an invalid or repeated module ID or an invalid category.
    Module& add(std::string id, std::string name, std::string description, Category category);
    // Call once all modules are registered; wires settings to change notifications.
    void finalize();

    [[nodiscard]] const std::vector<std::unique_ptr<Module>>& modules() const { return modules_; }
    [[nodiscard]] Module* find(std::string_view id) const;
    [[nodiscard]] std::vector<Module*> inCategory(Category c) const;
    [[nodiscard]] Setting* findSetting(std::string_view moduleId, std::string_view settingId) const;

    void setListener(Listener l) { listener_ = std::move(l); }
    void notifyChanged(Module* module, Setting* setting);
    // Counts every change (batched changes included); persistence uses it to detect unsaved state.
    [[nodiscard]] uint64_t revision() const { return revision_; }

    // Toggles every module bound to `key`; returns the toggled modules (for notifications).
    std::vector<Module*> handleKey(int key);

    [[nodiscard]] json::Value save() const;
    void load(const json::Value& v);
    // Batch updates (preset load) emit a single notification. Batches nest; an unbalanced endBatch is ignored.
    void beginBatch() { ++batch_; }
    void endBatch();
    [[nodiscard]] bool inBatch() const { return batch_ > 0; }

private:
    std::vector<std::unique_ptr<Module>> modules_;
    Listener listener_;
    uint64_t revision_ = 0;
    int batch_ = 0;
    bool batchDirty_ = false;
};

}  // namespace motchi::app
