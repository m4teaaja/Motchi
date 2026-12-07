#define NOMINMAX
#include "credential_store.hpp"
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <wincrypt.h>
#include <sodium.h>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace motchi::credential_qa {
namespace {
constexpr std::size_t data_limit = 4096, file_limit = 16384;
constexpr wchar_t key_file[] = L"device-key.dpapi";
constexpr wchar_t session_file[] = L"remembered-session.dpapi";
constexpr char key_entropy[] = "Motchi.Standalone.DeviceKey.v1";
constexpr char session_entropy[] = "Motchi.Standalone.RememberedSession.v1";

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE h) : value(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& h) noexcept : value(h.value) { h.value = INVALID_HANDLE_VALUE; }
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};
struct Buffer {
    std::vector<unsigned char> bytes;
    ~Buffer() { if (!bytes.empty()) sodium_memzero(bytes.data(), bytes.size()); }
};
struct Local {
    HLOCAL value = nullptr;
    ~Local() { if (value) LocalFree(value); }
};
struct Security {
    std::vector<unsigned char> token;
    Local descriptor;
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    PSID sid = nullptr;
    bool initialize() {
        HANDLE raw = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
        Handle handle(raw);
        DWORD length = 0;
        GetTokenInformation(handle.value, TokenUser, nullptr, 0, &length);
        if (length == 0 || length > 65536) return false;
        token.resize(length);
        if (!GetTokenInformation(handle.value, TokenUser, token.data(), length, &length)) return false;
        sid = reinterpret_cast<TOKEN_USER*>(token.data())->User.Sid;
        Local text;
        if (!ConvertSidToStringSidW(sid, reinterpret_cast<LPWSTR*>(&text.value))) return false;
        const auto sddl = L"O:" + std::wstring(static_cast<wchar_t*>(text.value)) +
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;" + static_cast<wchar_t*>(text.value) + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                reinterpret_cast<PSECURITY_DESCRIPTOR*>(&descriptor.value), nullptr)) return false;
        attributes.lpSecurityDescriptor = descriptor.value;
        return true;
    }
    bool check(HANDLE handle) const {
        PSID owner = nullptr;
        PACL acl = nullptr;
        Local sd;
        if (GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                &owner, nullptr, &acl, nullptr,
                reinterpret_cast<PSECURITY_DESCRIPTOR*>(&sd.value)) != ERROR_SUCCESS ||
            !owner || !EqualSid(owner, sid) || !acl || acl->AceCount == 0) return false;
        for (DWORD i = 0; i < acl->AceCount; ++i) {
            void* raw = nullptr;
            if (!GetAce(acl, i, &raw)) return false;
            auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
            if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
                (!EqualSid(&ace->SidStart, sid) && !IsWellKnownSid(&ace->SidStart, WinLocalSystemSid))) return false;
        }
        return true;
    }
};
bool identity(HANDLE handle, bool directory) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory) return false;
    return directory || info.nNumberOfLinks == 1;
}
Status failure() {
    return GetLastError() == ERROR_FILE_NOT_FOUND ? Status::missing : Status::unavailable;
}
bool pin_tree(const std::filesystem::path& path, std::vector<Handle>& pins) {
    auto current = path.root_path();
    for (const auto& part : path.relative_path()) {
        current /= part;
        Handle handle(CreateFileW(current.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!handle || !identity(handle.value, true)) return false;
        pins.emplace_back(std::move(handle));
    }
    return true;
}
Status protect(std::span<const unsigned char> input, const char* entropy, bool encrypt, Buffer& result) {
    if (input.empty() || input.size() > (encrypt ? data_limit : file_limit)) return Status::invalid;
    DATA_BLOB in{static_cast<DWORD>(input.size()), const_cast<BYTE*>(input.data())};
    DATA_BLOB additional{static_cast<DWORD>(std::strlen(entropy)),
                         reinterpret_cast<BYTE*>(const_cast<char*>(entropy))};
    DATA_BLOB out{};
    struct Release {
        DATA_BLOB& value;
        ~Release() {
            if (value.pbData) { SecureZeroMemory(value.pbData, value.cbData); LocalFree(value.pbData); }
        }
    } release{out};
    // User scope only. CRYPTPROTECT_LOCAL_MACHINE is never passed.
    const BOOL ok = encrypt ? CryptProtectData(&in, nullptr, &additional, nullptr, nullptr,
                                               CRYPTPROTECT_UI_FORBIDDEN, &out)
                           : CryptUnprotectData(&in, nullptr, &additional, nullptr, nullptr,
                                                 CRYPTPROTECT_UI_FORBIDDEN, &out);
    const bool valid = ok && out.pbData && out.cbData > 0 &&
                       out.cbData <= (encrypt ? file_limit : data_limit);
    if (valid) result.bytes.assign(out.pbData, out.pbData + out.cbData);
    return valid ? Status::ok : Status::invalid;
}
} // namespace

struct Store::Impl {
    std::filesystem::path root;
    std::vector<Handle> pins;
    Security security;
    std::mutex mutex;
    WriteFault fault = WriteFault::none;

    Handle lock() {
        Handle handle(CreateFileW((root / L".credential-store.lock").c_str(),
            GENERIC_READ | GENERIC_WRITE | READ_CONTROL, 0, &security.attributes, OPEN_ALWAYS,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!handle || !identity(handle.value, false) || !security.check(handle.value)) return {};
        return handle;
    }
    Status read(const wchar_t* name, const char* entropy, Buffer& plaintext) {
        Handle file(CreateFileW((root / name).c_str(), GENERIC_READ | READ_CONTROL, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!file) return failure();
        if (!identity(file.value, false) || !security.check(file.value)) return Status::invalid;
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.value, &size) || size.QuadPart <= 0 || size.QuadPart > file_limit)
            return Status::invalid;
        Buffer ciphertext;
        ciphertext.bytes.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD count = 0;
        if (!ReadFile(file.value, ciphertext.bytes.data(), static_cast<DWORD>(ciphertext.bytes.size()), &count, nullptr) ||
            count != ciphertext.bytes.size()) return Status::unavailable;
        return protect(ciphertext.bytes, entropy, false, plaintext);
    }
    Status write(const wchar_t* name, const char* entropy, std::span<const unsigned char> plain, bool replace) {
        Buffer ciphertext;
        auto status = protect(plain, entropy, true, ciphertext);
        if (status != Status::ok) return status;
        std::array<unsigned char, 12> random{};
        randombytes_buf(random.data(), random.size());
        std::array<char, 25> hex{};
        sodium_bin2hex(hex.data(), hex.size(), random.data(), random.size());
        std::wstring suffix(hex.begin(), hex.end() - 1);
        auto temp = root / (std::wstring(name) + L".tmp-" + suffix);
        Handle file(CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE | READ_CONTROL,
            FILE_SHARE_READ, &security.attributes, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!file) return Status::unavailable;
        // Delete through the exact handle on every failure, never an untrusted
        // path or a guessed glob. FileRenameInfo keeps the handle throughout commit.
        struct Cleanup {
            HANDLE file;
            bool committed = false;
            ~Cleanup() {
                if (!committed) {
                    FILE_DISPOSITION_INFO info{TRUE};
                    SetFileInformationByHandle(file, FileDispositionInfo, &info, sizeof(info));
                }
            }
        } cleanup{file.value};
        const auto injected = fault;
        fault = WriteFault::none;
        if (!identity(file.value, false) || !security.check(file.value)) return Status::invalid;
        if (injected == WriteFault::after_create) return Status::unavailable;
        DWORD written = 0;
        if (!WriteFile(file.value, ciphertext.bytes.data(), static_cast<DWORD>(ciphertext.bytes.size()), &written, nullptr) ||
            written != ciphertext.bytes.size()) return Status::unavailable;
        if (injected == WriteFault::after_write || !FlushFileBuffers(file.value) ||
            injected == WriteFault::after_flush) return Status::unavailable;
        const auto target = (root / name).wstring();
        const auto size = sizeof(FILE_RENAME_INFO) + target.size() * sizeof(wchar_t);
        std::vector<unsigned char> storage(size);
        auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(storage.data());
        rename->ReplaceIfExists = replace ? TRUE : FALSE;
        rename->RootDirectory = nullptr;
        rename->FileNameLength = static_cast<DWORD>(target.size() * sizeof(wchar_t));
        std::memcpy(rename->FileName, target.data(), rename->FileNameLength);
        if (!SetFileInformationByHandle(file.value, FileRenameInfo, rename, static_cast<DWORD>(size))) {
            const auto error = GetLastError();
            return error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS ? Status::exists : Status::unavailable;
        }
        cleanup.committed = true;
        return Status::ok;
    }
};

Store::Store(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Store::~Store() = default;
Status Store::open_for_test(const std::filesystem::path& output, const std::wstring& leaf,
                            std::unique_ptr<Store>& store) {
    store.reset();
    if (sodium_init() < 0 || leaf.empty() || leaf.size() > 40 ||
        !std::all_of(leaf.begin(), leaf.end(), [](wchar_t c) {
            return (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'-';
        })) return Status::invalid;
    auto normalized = output;
    normalized.make_preferred();
    const auto text = normalized.wstring();
    if (!output.is_absolute() || output.root_name().wstring().size() != 2 || text.size() > 180 ||
        output != output.lexically_normal() || text.find(L':', 2) != std::wstring::npos ||
        text.find(L'\0') != std::wstring::npos || GetDriveTypeW(normalized.root_path().c_str()) != DRIVE_FIXED)
        return Status::invalid;
    for (const auto& part : output.relative_path()) {
        const auto name = part.wstring();
        if (name.empty() || name.back() == L'.' || name.back() == L' ' || name == L"..") return Status::invalid;
    }
    auto impl = std::make_unique<Impl>();
    if (!impl->security.initialize() || !pin_tree(normalized, impl->pins)) return Status::unavailable;
    impl->root = std::filesystem::path(L"\\\\?\\" + (normalized / (L"credential-store-qa-" + leaf)).wstring());
    if (!CreateDirectoryW(impl->root.c_str(), &impl->security.attributes) && GetLastError() != ERROR_ALREADY_EXISTS)
        return Status::unavailable;
    Handle root(CreateFileW(impl->root.c_str(), GENERIC_READ | READ_CONTROL,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!root || !identity(root.value, true) || !impl->security.check(root.value)) return Status::invalid;
    impl->pins.emplace_back(std::move(root));
    store.reset(new Store(std::move(impl)));
    return Status::ok;
}

std::array<unsigned char, 32> DeviceKey::public_key() const noexcept {
    std::array<unsigned char, 32> result{};
    if (valid_) std::copy(private_.bytes.begin() + 32, private_.bytes.end(), result.begin());
    return result;
}
Status DeviceKey::sign(std::span<const unsigned char> message,
                       std::array<unsigned char, 64>& signature) const noexcept {
    signature.fill(0);
    if (!valid_ || message.size() > data_limit) return Status::invalid;
    return crypto_sign_detached(signature.data(), nullptr, message.data(), message.size(),
                                private_.bytes.data()) == 0 ? Status::ok : Status::unavailable;
}
Status Store::load_device_key(DeviceKey& key) {
    key.private_.clear(); key.valid_ = false;
    std::lock_guard guard(impl_->mutex);
    auto lock = impl_->lock();
    if (!lock) return Status::unavailable;
    Buffer plain;
    auto status = impl_->read(key_file, key_entropy, plain);
    if (status != Status::ok) return status;
    if (plain.bytes.size() != 64) return Status::invalid;
    Secret<64> derived;
    std::array<unsigned char, 32> public_key{};
    crypto_sign_seed_keypair(public_key.data(), derived.bytes.data(), plain.bytes.data());
    if (sodium_memcmp(derived.bytes.data(), plain.bytes.data(), 64) != 0) return Status::invalid;
    std::copy(plain.bytes.begin(), plain.bytes.end(), key.private_.bytes.begin());
    key.valid_ = true;
    return Status::ok;
}
Status Store::create_device_key(DeviceKey& key) {
    key.private_.clear(); key.valid_ = false;
    std::lock_guard guard(impl_->mutex);
    auto lock = impl_->lock();
    if (!lock) return Status::unavailable;
    Secret<64> private_key;
    std::array<unsigned char, 32> public_key{};
    if (crypto_sign_keypair(public_key.data(), private_key.bytes.data()) != 0) return Status::unavailable;
    const auto status = impl_->write(key_file, key_entropy, private_key.bytes, false);
    if (status == Status::ok) { key.private_.bytes = private_key.bytes; key.valid_ = true; }
    return status;
}
Status Store::load_session(Session& token) {
    token.clear();
    std::lock_guard guard(impl_->mutex);
    auto lock = impl_->lock();
    if (!lock) return Status::unavailable;
    Buffer plain;
    auto status = impl_->read(session_file, session_entropy, plain);
    if (status != Status::ok) return status;
    if (plain.bytes.size() != token.bytes.size()) return Status::invalid;
    std::copy(plain.bytes.begin(), plain.bytes.end(), token.bytes.begin());
    return Status::ok;
}
Status Store::store_session(std::span<const unsigned char> token) {
    if (token.size() != 32) return Status::invalid;
    std::lock_guard guard(impl_->mutex);
    auto lock = impl_->lock();
    if (!lock) return Status::unavailable;
    Buffer plain;
    const auto status = impl_->read(session_file, session_entropy, plain);
    if (status != Status::missing) return status == Status::ok ? Status::exists : status;
    return impl_->write(session_file, session_entropy, token, false);
}
Status Store::rotate_session(std::span<const unsigned char> predecessor,
                             std::span<const unsigned char> successor) {
    if (predecessor.size() != 32 || successor.size() != 32) return Status::invalid;
    std::lock_guard guard(impl_->mutex);
    auto lock = impl_->lock();
    if (!lock) return Status::unavailable;
    Buffer plain;
    const auto status = impl_->read(session_file, session_entropy, plain);
    if (status != Status::ok) return status;
    if (plain.bytes.size() != 32) return Status::invalid;
    if (sodium_memcmp(plain.bytes.data(), predecessor.data(), 32) != 0) return Status::changed;
    return impl_->write(session_file, session_entropy, successor, true);
}
Status Store::clear_session() {
    std::lock_guard guard(impl_->mutex);
    auto lock = impl_->lock();
    if (!lock) return Status::unavailable;
    Handle file(CreateFileW((impl_->root / session_file).c_str(), DELETE | FILE_READ_ATTRIBUTES | READ_CONTROL,
        0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!file) return failure() == Status::missing ? Status::ok : Status::unavailable;
    if (!identity(file.value, false) || !impl_->security.check(file.value)) return Status::invalid;
    FILE_DISPOSITION_INFO info{TRUE};
    return SetFileInformationByHandle(file.value, FileDispositionInfo, &info, sizeof(info)) ? Status::ok : Status::unavailable;
}
void Store::set_write_fault_for_test(WriteFault fault) {
    std::lock_guard guard(impl_->mutex);
    impl_->fault = fault;
}
} // namespace motchi::credential_qa
