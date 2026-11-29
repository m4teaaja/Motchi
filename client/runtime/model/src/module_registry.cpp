// Provenance: reference A native/src/app/module_registry.cpp (SHA-256 dd88cf79a56396997eed956531d187ef1969b51804961404cfe645150cdcf8e2),
// adapted: include paths, ID validation and duplicate rejection, per-module default enabled state.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#include "motchi/model/module_registry.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

#include "motchi/model/ids.h"

namespace motchi::app {

const char* categoryName(Category c) {
    switch (c) {
        case Category::Combat: return "Combat";
        case Category::Movement: return "Movement";
        case Category::Render: return "Render";
        case Category::Player: return "Player";
        case Category::World: return "World";
        case Category::Client: return "Client";
        default: return "?";
    }
}

const char* categoryId(Category c) {
    switch (c) {
        case Category::Combat: return "combat";
        case Category::Movement: return "movement";
        case Category::Render: return "render";
        case Category::Player: return "player";
        case Category::World: return "world";
        case Category::Client: return "client";
        default: return "unknown";
    }
}

Module::Module(std::string id, std::string name, std::string description, Category category)
    : id_(std::move(id)), name_(std::move(name)), description_(std::move(description)), category_(category) {}

void Module::setEnabled(bool on) {
    if (!toggleable_ || on == enabled_) return;
    enabled_ = on;
    if (registry_) registry_->notifyChanged(this, nullptr);
}

bool Module::matches(std::string_view query) const {
    if (query.empty()) return true;
    auto lower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    auto it = std::search(name_.begin(), name_.end(), query.begin(), query.end(),
                          [&](char a, char b) { return lower(static_cast<unsigned char>(a)) == lower(static_cast<unsigned char>(b)); });
    return it != name_.end();
}

void Module::attach(ModuleRegistry* registry) {
    registry_ = registry;
    if (!bind_ && toggleable_) bind_ = &add<KeybindSetting>("bind", "Bind", "Key that toggles this module in-game.");
    for (auto& s : settings_) s->attach(registry, this);
}

json::Value Module::save() const {
    json::Value o = json::Value::object();
    if (toggleable_) o.set("enabled", enabled_);
    json::Value settings = json::Value::object();
    for (const auto& s : settings_) {
        json::Value v = s->save();
        if (v.type() != json::Value::Type::Null) settings.set(s->id(), std::move(v));
    }
    o.set("settings", std::move(settings));
    return o;
}

void Module::load(const json::Value& v) {
    if (toggleable_) {
        const json::Value* e = v.find("enabled");
        setEnabled(e && e->isBool() ? e->asBool(defaultEnabled_) : defaultEnabled_);
    }
    const json::Value* settings = v.find("settings");
    for (auto& s : settings_) {
        const json::Value* sv = settings ? settings->find(s->id()) : nullptr;
        if (sv) s->load(*sv);
        else s->reset();
    }
}

Module& ModuleRegistry::add(std::string id, std::string name, std::string description, Category category) {
    if (!isValidId(id)) throw std::invalid_argument("invalid module ID");
    if (static_cast<size_t>(category) >= kCategoryCount) throw std::invalid_argument("invalid category");
    if (find(id)) throw std::invalid_argument("duplicate module ID: " + id);
    modules_.push_back(std::make_unique<Module>(std::move(id), std::move(name), std::move(description), category));
    return *modules_.back();
}

void ModuleRegistry::finalize() {
    for (auto& m : modules_) m->attach(this);
}

Module* ModuleRegistry::find(std::string_view id) const {
    for (const auto& m : modules_)
        if (m->id() == id) return m.get();
    return nullptr;
}

std::vector<Module*> ModuleRegistry::inCategory(Category c) const {
    std::vector<Module*> out;
    for (const auto& m : modules_)
        if (m->category() == c) out.push_back(m.get());
    return out;
}

Setting* ModuleRegistry::findSetting(std::string_view moduleId, std::string_view settingId) const {
    const Module* m = find(moduleId);
    if (!m) return nullptr;
    for (const auto& s : m->settings())
        if (s->id() == settingId) return s.get();
    return nullptr;
}

void ModuleRegistry::notifyChanged(Module* module, Setting* setting) {
    ++revision_;
    if (batch_ > 0) {
        batchDirty_ = true;
        return;
    }
    if (listener_) listener_(module, setting);
}

void ModuleRegistry::endBatch() {
    if (batch_ > 0 && --batch_ == 0 && batchDirty_) {
        batchDirty_ = false;
        if (listener_) listener_(nullptr, nullptr);
    }
}

std::vector<Module*> ModuleRegistry::handleKey(int key) {
    std::vector<Module*> toggled;
    if (key <= 0) return toggled;
    for (auto& m : modules_) {
        if (m->toggleable() && m->hasBind() && m->bind().key() == key) {
            m->toggle();
            toggled.push_back(m.get());
        }
    }
    return toggled;
}

json::Value ModuleRegistry::save() const {
    json::Value o = json::Value::object();
    for (const auto& m : modules_) o.set(m->id(), m->save());
    return o;
}

void ModuleRegistry::load(const json::Value& v) {
    beginBatch();
    for (auto& m : modules_) {
        if (const json::Value* mv = v.find(m->id())) m->load(*mv);
    }
    endBatch();
}

}  // namespace motchi::app
