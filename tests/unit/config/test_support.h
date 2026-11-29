// Shared helpers for the S03 configuration tests (unit and integration): temporary directories, byte-level file
// access and a fault-injecting file system. Test-only; independently authored.
// Copyright (c) 2026 The Motchi authors. MIT License.
#pragma once
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "motchi/config/config_store.h"
#include "motchi/config/file_system.h"
#include "motchi/model/demo_modules.h"
#include "motchi/platform/win32.h"

namespace motchi::test {

namespace fs = std::filesystem;

// A fresh directory under the system temp directory, removed (best effort) on destruction.
class TempDir {
public:
    explicit TempDir(const std::string& label) {
        static std::atomic<int> counter{0};
        path_ = fs::temp_directory_path() /
                ("motchi-s03-" + label + "-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(++counter));
        std::error_code ec;
        fs::remove_all(path_, ec);
        fs::create_directories(path_);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    [[nodiscard]] const fs::path& path() const { return path_; }
    // The configuration root used by the tests: a not-yet-existing child, so the store creates it.
    [[nodiscard]] fs::path root() const { return path_ / "cfg"; }

private:
    fs::path path_;
};

inline std::string readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
inline void writeAll(const fs::path& p, const std::string& data) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
}
inline bool fileExists(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}
// Sorted names of the files directly inside `dir`.
inline std::vector<std::string> fileNames(const fs::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file()) out.push_back(e.path().filename().string());
    std::sort(out.begin(), out.end());
    return out;
}
inline bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}
inline config::ScopedRoot rootOf(const fs::path& p) {
    auto r = config::ScopedRoot::make(p);
    if (!r) throw std::runtime_error("test root rejected: " + p.string());
    return std::move(*r);
}

// ---- fault injection -----------------------------------------------------------------------------------------

enum class Op { Stat, Read, CreateDir, WriteNew, Replace, Rename, Remove, CopyNew, List, Lock };
enum class Mode {
    Fail,            // return `code` without touching the disk
    TornWrite,       // WriteNew: leave half of the data in the temp file, then "crash"
    Crash,           // Replace: do nothing and "crash" (every later call fails; the temp file stays behind)
    PartialReplace,  // Replace: move the target to the backup name, then report ReplacePartial
};

struct Rule {
    Op op = Op::Stat;
    int skip = 0;    // matching calls to let through first
    int times = 1;   // how many calls to fail (-1 forever)
    config::IoCode code = config::IoCode::Injected;
    Mode mode = Mode::Fail;
    std::string pathContains;  // empty matches every path
};

// Wraps the real file system; the disk stays real, so a test can inspect exactly what a failure left behind.
class FaultFs final : public config::FileSystem {
public:
    FaultFs() : real_(config::defaultFileSystem()) {}
    void add(Rule r) { rules_.push_back(std::move(r)); }
    [[nodiscard]] bool crashed() const { return crashed_; }
    [[nodiscard]] const std::vector<std::string>& log() const { return log_; }
    [[nodiscard]] int sleeps() const { return sleeps_; }
    [[nodiscard]] int count(const std::string& prefix) const {
        int n = 0;
        for (const auto& l : log_)
            if (l.rfind(prefix, 0) == 0) ++n;
        return n;
    }

    config::IoStatus stat(const fs::path& p, config::FileStat& out) override {
        if (auto s = gate(Op::Stat, "stat", p)) return *s;
        return real_->stat(p, out);
    }
    config::IoStatus readFile(const fs::path& p, size_t maxBytes, std::string& out, bool followLinks) override {
        if (auto s = gate(Op::Read, "read", p)) return *s;
        return real_->readFile(p, maxBytes, out, followLinks);
    }
    config::IoStatus createDirectory(const fs::path& p) override {
        if (auto s = gate(Op::CreateDir, "mkdir", p)) return *s;
        return real_->createDirectory(p);
    }
    config::IoStatus writeNew(const fs::path& p, std::string_view data) override {
        const Rule* r = match(Op::WriteNew, p);
        log_.push_back("writeNew " + p.filename().string() + " in " + p.parent_path().filename().string());
        if (crashed_) return dead();
        if (r && r->mode == Mode::TornWrite) {
            (void)real_->writeNew(p, data.substr(0, data.size() / 2));
            crashed_ = true;
            return dead();
        }
        if (r) return fail(r->code);
        return real_->writeNew(p, data);
    }
    config::IoStatus replace(const fs::path& target, const fs::path& tmp, const fs::path* backup) override {
        const Rule* r = match(Op::Replace, target);
        log_.push_back("replace " + target.filename().string() + (backup ? " +backup" : ""));
        if (crashed_) return dead();
        if (r && r->mode == Mode::Crash) {
            crashed_ = true;
            return dead();
        }
        if (r && r->mode == Mode::PartialReplace && backup) {
            (void)real_->rename(target, *backup, true);
            config::IoStatus s;
            s.code = config::IoCode::ReplacePartial;
            return s;
        }
        if (r) return fail(r->code);
        return real_->replace(target, tmp, backup);
    }
    config::IoStatus rename(const fs::path& from, const fs::path& to, bool replaceExisting) override {
        if (auto s = gate(Op::Rename, "rename", from)) return *s;
        return real_->rename(from, to, replaceExisting);
    }
    config::IoStatus remove(const fs::path& p) override {
        if (auto s = gate(Op::Remove, "remove", p)) return *s;
        return real_->remove(p);
    }
    config::IoStatus copyNew(const fs::path& from, const fs::path& to) override {
        if (auto s = gate(Op::CopyNew, "copy", to)) return *s;
        return real_->copyNew(from, to);
    }
    config::IoStatus listFiles(const fs::path& dir, size_t maxEntries, std::vector<std::string>& names) override {
        if (auto s = gate(Op::List, "list", dir)) return *s;
        return real_->listFiles(dir, maxEntries, names);
    }
    config::IoStatus lock(const fs::path& p, std::unique_ptr<config::FileLock>& out) override {
        if (auto s = gate(Op::Lock, "lock", p)) return *s;
        return real_->lock(p, out);
    }
    std::string tempSuffix() override { return real_->tempSuffix(); }
    void sleepMs(uint32_t) override { ++sleeps_; }

private:
    static config::IoStatus fail(config::IoCode c) {
        config::IoStatus s;
        s.code = c;
        return s;
    }
    static config::IoStatus dead() { return fail(config::IoCode::Injected); }

    const Rule* match(Op op, const fs::path& p) {
        const std::string name = p.string();
        for (Rule& r : rules_) {
            if (r.op != op || r.times == 0) continue;
            if (!r.pathContains.empty() && name.find(r.pathContains) == std::string::npos) continue;
            if (r.skip > 0) {
                --r.skip;
                continue;
            }
            if (r.times > 0) --r.times;
            return &r;
        }
        return nullptr;
    }
    std::optional<config::IoStatus> gate(Op op, const char* what, const fs::path& p) {
        const Rule* r = match(op, p);
        log_.push_back(std::string(what) + " " + p.filename().string());
        if (crashed_) return dead();
        if (r) return fail(r->code);
        return std::nullopt;
    }

    std::shared_ptr<config::FileSystem> real_;
    std::vector<Rule> rules_;
    std::vector<std::string> log_;
    bool crashed_ = false;
    int sleeps_ = 0;
};

}  // namespace motchi::test
