// Copyright (c) 2026 The Motchi authors. MIT License.
#include "clipboard.h"

#include <algorithm>
#include <cstring>

#include "motchi/core/scope_exit.h"
#include "motchi/platform/utf16.h"

namespace motchi::host {

size_t Clipboard::readUtf8(std::span<char> buffer) {
    if (!owner_ || !OpenClipboard(owner_)) return 0;
    ScopeExit close([] { CloseClipboard(); });
    const HANDLE memory = GetClipboardData(CF_UNICODETEXT);
    if (!memory) return 0;
    const size_t units = GlobalSize(memory) / sizeof(wchar_t);
    const auto* first = static_cast<const wchar_t*>(GlobalLock(memory));
    if (!first) return 0;
    ScopeExit unlock([memory] { GlobalUnlock(memory); });
    const auto* limit = first + std::min(units, buffer.size() + 1);
    const auto* end = std::find(first, limit, L'\0');
    if (end == limit) return 0;
    const auto utf8 = utf::fromWideStrict({first, static_cast<size_t>(end - first)}, buffer.size());
    if (!utf8 || utf8->size() > buffer.size()) return 0;
    std::memcpy(buffer.data(), utf8->data(), utf8->size());
    return utf8->size();
}

bool Clipboard::writeUtf8(std::string_view text) {
    if (!owner_) return false;
    const auto wide = utf::toWideStrict(text, kMaxBytes);
    if (!wide) return false;
    const auto bytes = (wide->size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return false;
    ScopeExit free([&memory] { if (memory) GlobalFree(memory); });
    void* data = GlobalLock(memory);
    if (!data) return false;
    std::memcpy(data, wide->c_str(), bytes);
    GlobalUnlock(memory);
    if (!OpenClipboard(owner_)) return false;
    ScopeExit close([] { CloseClipboard(); });
    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, memory)) return false;
    memory = nullptr;  // The system owns the handle after SetClipboardData succeeds.
    return true;
}

}  // namespace motchi::host
