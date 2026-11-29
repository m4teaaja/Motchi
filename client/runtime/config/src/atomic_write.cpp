// Behaviour adapted from reference A native/src/app/config_store.cpp `writeFileAtomic` (SHA-256
// 65e7a29f5f0a625b146e0c1539b9ece844138574dd25deca1151f2879e1a2fe0). See NOTICE-A.md in this library.
// Copyright (c) 2026 The Motchi authors. MIT License.
#include "motchi/config/atomic_write.h"

#include <string>
#include <vector>

namespace motchi::config {

IoStatus writeFileAtomic(FileSystem& fs, const std::filesystem::path& target, std::string_view data,
                         const std::filesystem::path* backup, const AtomicWriteOptions& options) {
    IoStatus last;
    last.code = IoCode::Other;
    const int attempts = options.attempts < 1 ? 1 : options.attempts;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt > 0) fs.sleepMs(options.retryDelayMs * static_cast<uint32_t>(attempt));
        const std::filesystem::path tmp = target.parent_path() / (target.filename().string() + "." + fs.tempSuffix());

        IoStatus st = fs.writeNew(tmp, data);  // leaves nothing behind when it fails
        if (!st.ok()) {
            last = st;
            if (st.transient() || st.code == IoCode::AlreadyExists) continue;  // a new temp name next time
            return st;
        }
        st = fs.replace(target, tmp, backup);
        if (st.ok()) return st;
        last = st;

        if (st.code == IoCode::ReplacePartial && backup) {
            // The previous copy may have been moved to the backup name while the target is gone: put it back so
            // the configuration never disappears because of an interrupted replace.
            FileStat t;
            FileStat b;
            if (fs.stat(target, t).ok() && !t.exists && fs.stat(*backup, b).ok() && b.exists)
                (void)fs.rename(*backup, target, false);
        }
        (void)fs.remove(tmp);
        if (!st.transient()) return st;
    }
    return last;
}

bool isTempFileName(std::string_view name) {
    const size_t dot = name.rfind(".tmp");
    if (dot == std::string_view::npos || dot == 0) return false;
    const std::string_view rest = name.substr(dot + 4);
    const size_t dash = rest.find('-');
    if (dash == std::string_view::npos || dash == 0 || dash + 1 >= rest.size()) return false;
    for (size_t i = 0; i < rest.size(); ++i) {
        if (i == dash) continue;
        if (rest[i] < '0' || rest[i] > '9') return false;
    }
    return true;
}

size_t removeOrphanTemps(FileSystem& fs, const std::filesystem::path& dir,
                         const std::function<bool(std::string_view target)>& ownsTarget) {
    std::vector<std::string> names;
    if (!fs.listFiles(dir, 1024, names).ok()) return 0;
    size_t removed = 0;
    for (const std::string& n : names) {
        if (!isTempFileName(n)) continue;
        const std::string_view target = std::string_view(n).substr(0, n.rfind(".tmp"));
        if (!ownsTarget(target)) continue;
        if (fs.remove(dir / n).ok()) ++removed;
    }
    return removed;
}

}  // namespace motchi::config
