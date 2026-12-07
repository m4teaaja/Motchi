#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace motchi::credential_qa {

enum class Status { ok, missing, invalid, unavailable, exists, changed };
enum class WriteFault { none, after_create, after_write, after_flush };

// Owned, noncopyable secret buffers are erased on destruction and failed loads.
template <std::size_t N> struct Secret {
    std::array<unsigned char, N> bytes{};
    Secret() = default;
    Secret(const Secret&) = delete;
    Secret& operator=(const Secret&) = delete;
    ~Secret() { clear(); }
    void clear() noexcept {
        volatile unsigned char* p = bytes.data();
        for (std::size_t i = 0; i < N; ++i) p[i] = 0;
    }
};
using Session = Secret<32>;

class DeviceKey {
public:
    std::array<unsigned char, 32> public_key() const noexcept;
    Status sign(std::span<const unsigned char> message,
                std::array<unsigned char, 64>& signature) const noexcept;
private:
    friend class Store;
    Secret<64> private_;
    bool valid_ = false;
};

// QA ONLY: no default path, LocalAppData lookup, provider selection, network or
// shipping linkage. output must be an existing disposable test-output directory;
// storage is a newly created protected child named by a bounded leaf identifier.
// Cooperating stores serialize with a nonwaiting exclusive file handle.
class Store {
public:
    static Status open_for_test(const std::filesystem::path& output,
                               const std::wstring& leaf, std::unique_ptr<Store>& store);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    Status load_device_key(DeviceKey& key);
    Status create_device_key(DeviceKey& key);
    Status load_session(Session& token);
    Status store_session(std::span<const unsigned char> token);
    Status rotate_session(std::span<const unsigned char> predecessor,
                          std::span<const unsigned char> successor);
    Status clear_session(); // Missing is success; corrupt bytes can be removed.
    void set_write_fault_for_test(WriteFault fault);
private:
    struct Impl;
    explicit Store(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace motchi::credential_qa
