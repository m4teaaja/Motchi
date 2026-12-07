#define NOMINMAX
#include "credential_store.hpp"
#include <windows.h>
#include <sddl.h>
#include <wincrypt.h>
#include <winioctl.h>
#include <sodium.h>
#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace motchi::credential_qa;
namespace fs = std::filesystem;
namespace {
constexpr char key_entropy[] = "Motchi.Standalone.DeviceKey.v1";
constexpr char session_entropy[] = "Motchi.Standalone.RememberedSession.v1";
void require(bool condition, const char* assertion) {
    if (!condition) throw std::runtime_error(assertion);
}
std::vector<unsigned char> read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    require(static_cast<bool>(input), "fixture read failed");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void write_file(const fs::path& path, std::span<const unsigned char> bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(static_cast<bool>(output), "fixture write failed");
}
void make_junction(const fs::path& link, const fs::path& target) {
    require(CreateDirectoryW(link.c_str(), nullptr), "junction directory creation failed");
    HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    require(handle != INVALID_HANDLE_VALUE, "junction directory open failed");
    struct MountPoint {
        DWORD tag;
        WORD data_length, reserved, substitute_offset, substitute_length, print_offset, print_length;
    };
    auto physical = target.wstring();
    if (physical.starts_with(L"\\\\?\\")) physical.erase(0, 4);
    const auto substitute = L"\\??\\" + physical;
    const auto chars = substitute.size() + 1 + physical.size() + 1;
    std::vector<unsigned char> data(sizeof(MountPoint) + chars * sizeof(wchar_t));
    auto* point = reinterpret_cast<MountPoint*>(data.data());
    point->tag = IO_REPARSE_TAG_MOUNT_POINT;
    point->data_length = static_cast<WORD>(data.size() - 8);
    point->substitute_length = static_cast<WORD>(substitute.size() * sizeof(wchar_t));
    point->print_offset = static_cast<WORD>((substitute.size() + 1) * sizeof(wchar_t));
    point->print_length = static_cast<WORD>(physical.size() * sizeof(wchar_t));
    auto* names = data.data() + sizeof(MountPoint);
    std::memcpy(names, substitute.data(), point->substitute_length);
    std::memcpy(names + point->print_offset, physical.data(), point->print_length);
    DWORD returned = 0;
    const auto ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, data.data(),
                                    static_cast<DWORD>(data.size()), nullptr, 0, &returned, nullptr);
    CloseHandle(handle);
    require(ok, "junction creation failed");
}
// Independent Windows DPAPI oracle: exact Go entropy, no native-store helper.
std::vector<unsigned char> oracle(std::span<const unsigned char> bytes, const char* entropy, bool encrypt) {
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), const_cast<BYTE*>(bytes.data())};
    DATA_BLOB extra{static_cast<DWORD>(std::strlen(entropy)), reinterpret_cast<BYTE*>(const_cast<char*>(entropy))};
    DATA_BLOB output{};
    const BOOL ok = encrypt ? CryptProtectData(&input, nullptr, &extra, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)
                           : CryptUnprotectData(&input, nullptr, &extra, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    require(ok && output.pbData, "independent DPAPI oracle failed");
    std::vector<unsigned char> result(output.pbData, output.pbData + output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}
struct Fixture {
    fs::path output, root;
    std::wstring leaf;
    std::unique_ptr<Store> store;
    Fixture(const fs::path& directory, const std::wstring& label) : output(directory) {
        output.make_preferred();
        std::array<unsigned char, 4> random{};
        std::array<char, 9> text{};
        randombytes_buf(random.data(), random.size());
        sodium_bin2hex(text.data(), text.size(), random.data(), random.size());
        leaf = label + L"-" + std::wstring(text.begin(), text.end() - 1);
        root = fs::path(L"\\\\?\\" + (output / (L"credential-store-qa-" + leaf)).wstring());
        require(!fs::exists(root), "refusing reused credential fixture root");
        require(Store::open_for_test(output, leaf, store) == Status::ok, "protected disposable root creation failed");
    }
    ~Fixture() {
        store.reset();
        // This exact random child was created above; no glob or external root.
        std::error_code error;
        fs::remove_all(root, error);
    }
    void no_temps() const {
        for (const auto& entry : fs::directory_iterator(root))
            require(entry.path().filename().wstring().find(L".tmp-") == std::wstring::npos,
                    "owned temporary ciphertext survived failed commit");
    }
};
void round_trip(const fs::path& output) {
    Fixture f(output, L"roundtrip");
    DeviceKey first, loaded, duplicate;
    Session a, b, current;
    a.bytes.fill(0x51); b.bytes.fill(0xa6);
    require(f.store->load_device_key(loaded) == Status::missing, "missing key not reported");
    require(f.store->load_session(current) == Status::missing, "missing session not reported");
    require(f.store->clear_session() == Status::ok, "missing clear not idempotent");
    require(f.store->create_device_key(first) == Status::ok, "device create failed");
    const auto ciphertext = read_file(f.root / L"device-key.dpapi");
    auto private_bytes = oracle(ciphertext, key_entropy, false);
    require(private_bytes.size() == 64, "Go private-key representation differs");
    require(std::search(ciphertext.begin(), ciphertext.end(), private_bytes.begin(), private_bytes.end()) == ciphertext.end(),
            "private key present in ciphertext");
    sodium_memzero(private_bytes.data(), private_bytes.size());
    require(f.store->create_device_key(duplicate) == Status::exists, "duplicate key overwrote original");
    require(read_file(f.root / L"device-key.dpapi") == ciphertext, "duplicate create changed file bytes");
    require(f.store->load_device_key(loaded) == Status::ok && loaded.public_key() == first.public_key(), "device reload differs");
    std::array<unsigned char, 64> signature{};
    const std::array<unsigned char, 4> message{1, 2, 3, 4};
    require(loaded.sign(message, signature) == Status::ok &&
            crypto_sign_verify_detached(signature.data(), message.data(), message.size(), first.public_key().data()) == 0,
            "device signature invalid");
    std::vector<unsigned char> bound(4096, 0x5a);
    require(loaded.sign(bound, signature) == Status::ok, "4096-byte signature input rejected");
    bound.push_back(1);
    require(loaded.sign(bound, signature) == Status::invalid &&
            std::all_of(signature.begin(), signature.end(), [](auto c) { return c == 0; }), "oversize signature input accepted");
    require(f.store->store_session(a.bytes) == Status::ok, "session create failed");
    const auto old_bytes = read_file(f.root / L"remembered-session.dpapi");
    auto plain = oracle(old_bytes, session_entropy, false);
    require(std::equal(plain.begin(), plain.end(), a.bytes.begin(), a.bytes.end()), "Go session representation differs");
    sodium_memzero(plain.data(), plain.size());
    require(f.store->store_session(b.bytes) == Status::exists, "session create overwrote original");
    require(f.store->rotate_session(b.bytes, a.bytes) == Status::changed, "wrong predecessor accepted");
    require(read_file(f.root / L"remembered-session.dpapi") == old_bytes, "failed rotation changed original");
    require(f.store->rotate_session(a.bytes, b.bytes) == Status::ok, "valid rotation failed");
    require(f.store->load_session(current) == Status::ok && current.bytes == b.bytes, "successor did not round-trip");
    require(f.store->rotate_session(a.bytes, b.bytes) == Status::changed, "stale predecessor replay accepted");
    require(f.store->clear_session() == Status::ok && f.store->clear_session() == Status::ok, "clear not idempotent");
    require(f.store->load_session(current) == Status::missing &&
            std::all_of(current.bytes.begin(), current.bytes.end(), [](auto c) { return c == 0; }), "failed load retained secret");
    require(f.store->load_device_key(loaded) == Status::ok, "session clear removed device identity");
    f.no_temps();
    std::cout << "PASS key/session round-trip, independent DPAPI oracle, no-overwrite, CAS, clear, signing bounds\n";
}
void malformed(const fs::path& output) {
    Fixture f(output, L"invalid");
    Session a, current;
    a.bytes.fill(0x35);
    for (const std::size_t length : {0u, 31u, 33u, 4097u}) {
        std::vector<unsigned char> bad(length, 1);
        require(f.store->store_session(bad) == Status::invalid, "bad session input length accepted");
        require(f.store->rotate_session(bad, a.bytes) == Status::invalid &&
                f.store->rotate_session(a.bytes, bad) == Status::invalid, "bad rotation input length accepted");
    }
    require(!fs::exists(f.root / L"remembered-session.dpapi"), "bad input wrote a file");
    DeviceKey key;
    require(f.store->create_device_key(key) == Status::ok && f.store->store_session(a.bytes) == Status::ok, "malformed setup failed");
    auto key_blob = read_file(f.root / L"device-key.dpapi");
    auto session_blob = read_file(f.root / L"remembered-session.dpapi");
    write_file(f.root / L"device-key.dpapi", session_blob);
    write_file(f.root / L"remembered-session.dpapi", key_blob);
    require(f.store->load_device_key(key) == Status::invalid && f.store->load_session(current) == Status::invalid,
            "wrong-purpose DPAPI blobs accepted");
    require(key.public_key() == std::array<unsigned char, 32>{}, "failed key load retained prior key");
    require(f.store->store_session(a.bytes) == Status::invalid, "store replaced wrong-purpose value");
    auto private_key = oracle(key_blob, key_entropy, false);
    private_key[63] ^= 1;
    auto inconsistent = oracle(private_key, key_entropy, true);
    sodium_memzero(private_key.data(), private_key.size());
    write_file(f.root / L"device-key.dpapi", inconsistent);
    require(f.store->load_device_key(key) == Status::invalid, "inconsistent seed/public-key pair accepted");
    for (const std::size_t length : {32u, 63u, 65u}) {
        auto wrong = oracle(std::vector<unsigned char>(length, 1), key_entropy, true);
        write_file(f.root / L"device-key.dpapi", wrong);
        require(f.store->load_device_key(key) == Status::invalid, "invalid private-key length accepted");
    }
    for (const std::size_t length : {31u, 33u, 4097u}) {
        std::vector<unsigned char> wrong(length, 0x11);
        auto protected_wrong = oracle(wrong, session_entropy, true);
        write_file(f.root / L"remembered-session.dpapi", protected_wrong);
        require(f.store->load_session(current) == Status::invalid &&
                f.store->rotate_session(a.bytes, a.bytes) == Status::invalid, "invalid decrypted session length accepted");
    }
    for (const std::size_t length : {0u, 1u, 16384u, 16385u}) {
        std::vector<unsigned char> corrupt(length, 0xff);
        write_file(f.root / L"remembered-session.dpapi", corrupt);
        require(f.store->load_session(current) == Status::invalid && f.store->store_session(a.bytes) == Status::invalid,
                "corrupt or oversized envelope accepted/replaced");
    }
    session_blob.back() ^= 1;
    write_file(f.root / L"remembered-session.dpapi", session_blob);
    require(f.store->load_session(current) == Status::invalid, "tampered ciphertext accepted");
    require(f.store->clear_session() == Status::ok, "corrupt session could not be cleared");
    f.no_temps();
    std::cout << "PASS wrong-purpose, malformed, tampered, oversized and inconsistent-key rejection\n";
}
void atomic_failures(const fs::path& output) {
    Fixture f(output, L"atomic");
    Session a, b, current;
    a.bytes.fill(0x12); b.bytes.fill(0x34);
    const std::array<unsigned char, 3> sentinel{4, 5, 6};
    write_file(f.root / L"unrelated.part", sentinel);
    for (auto fault : {WriteFault::after_create, WriteFault::after_write, WriteFault::after_flush}) {
        f.store->set_write_fault_for_test(fault);
        require(f.store->store_session(a.bytes) == Status::unavailable, "injected create failure ignored");
        require(!fs::exists(f.root / L"remembered-session.dpapi"), "failed create published partial ciphertext");
        f.no_temps();
    }
    require(f.store->store_session(a.bytes) == Status::ok, "atomic setup failed");
    const auto old_bytes = read_file(f.root / L"remembered-session.dpapi");
    for (auto fault : {WriteFault::after_create, WriteFault::after_write, WriteFault::after_flush}) {
        f.store->set_write_fault_for_test(fault);
        require(f.store->rotate_session(a.bytes, b.bytes) == Status::unavailable, "injected rotate failure ignored");
        require(read_file(f.root / L"remembered-session.dpapi") == old_bytes, "failed rotation changed old ciphertext");
        f.no_temps();
    }
    HANDLE blocked = CreateFileW((f.root / L"remembered-session.dpapi").c_str(), GENERIC_READ, FILE_SHARE_READ,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    require(blocked != INVALID_HANDLE_VALUE, "locked target setup failed");
    const auto status = f.store->rotate_session(a.bytes, b.bytes);
    CloseHandle(blocked);
    require(status == Status::unavailable, "locked-target commit unexpectedly succeeded");
    f.no_temps();
    require(f.store->load_session(current) == Status::ok && current.bytes == a.bytes, "locked commit lost original");
    require(read_file(f.root / L"unrelated.part") == std::vector<unsigned char>(sentinel.begin(), sentinel.end()),
            "cleanup deleted unrelated content");
    require(f.store->rotate_session(a.bytes, b.bytes) == Status::ok, "retry after failed commit failed");
    f.no_temps();
    std::cout << "PASS faults after create/write/flush, blocked rename, exact-handle cleanup and retry\n";
}
void isolation(const fs::path& output) {
    Fixture f(output, L"isolation");
    std::unique_ptr<Store> other;
    require(Store::open_for_test(output, f.leaf, other) == Status::ok, "second store open failed");
    Session a, b, c, loaded;
    a.bytes.fill(1); b.bytes.fill(2); c.bytes.fill(3);
    require(f.store->store_session(a.bytes) == Status::ok, "concurrency setup failed");
    std::barrier start(3);
    Status left = Status::invalid, right = Status::invalid;
    std::thread first([&] { start.arrive_and_wait(); left = f.store->rotate_session(a.bytes, b.bytes); });
    std::thread second([&] { start.arrive_and_wait(); right = other->rotate_session(a.bytes, c.bytes); });
    start.arrive_and_wait(); first.join(); second.join();
    require((left == Status::ok) != (right == Status::ok), "two independent stores committed same predecessor");
    require(f.store->load_session(loaded) == Status::ok &&
            loaded.bytes == (left == Status::ok ? b.bytes : c.bytes), "concurrent winner not persisted");
    other.reset();
    const auto target = f.root / L"remembered-session.dpapi";
    const auto hardlink = f.root / L"extra-link";
    require(CreateHardLinkW(hardlink.c_str(), target.c_str(), nullptr), "hardlink fixture failed");
    require(f.store->load_session(loaded) == Status::invalid && f.store->clear_session() == Status::invalid,
            "multiply linked credential accepted or removed");
    require(DeleteFileW(hardlink.c_str()), "hardlink fixture cleanup failed");
    const auto old_root = fs::path(f.root.wstring() + L"-renamed");
    require(!MoveFileExW(f.root.c_str(), old_root.c_str(), 0), "pinned credential root renamed");
    require(Store::open_for_test(output, L"../escape", other) == Status::invalid &&
            Store::open_for_test(L"relative", L"valid", other) == Status::invalid, "unsafe root/leaf accepted");
    require(f.store->clear_session() == Status::ok, "identity fixture clear failed");
    require(CreateDirectoryW(target.c_str(), nullptr), "directory credential fixture failed");
    require(f.store->load_session(loaded) == Status::invalid && f.store->clear_session() == Status::invalid,
            "credential directory accepted or deleted");
    require(RemoveDirectoryW(target.c_str()), "directory credential cleanup failed");
    make_junction(target, f.root);
    require(f.store->load_session(loaded) == Status::invalid && f.store->clear_session() == Status::invalid,
            "credential junction accepted or removed");
    require(RemoveDirectoryW(target.c_str()), "credential junction cleanup failed");
    const auto junction = output / (L"credential-output-junction-" + f.leaf);
    make_junction(junction, f.root);
    const auto rejected = Store::open_for_test(junction, L"unexpected", other);
    require(RemoveDirectoryW(junction.c_str()), "output junction cleanup failed");
    require(rejected == Status::unavailable && !fs::exists(f.root / L"credential-store-qa-unexpected"),
            "junction output followed or modified external target");
    const auto broad_leaf = L"broad-" + f.leaf;
    const auto broad_root = output / (L"credential-store-qa-" + broad_leaf);
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    require(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;WD)", SDDL_REVISION_1,
                                                                 &descriptor, nullptr), "broad ACL fixture failed");
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    const auto created = CreateDirectoryW(broad_root.c_str(), &security);
    LocalFree(descriptor);
    require(created, "broad root creation failed");
    const auto broad_status = Store::open_for_test(output, broad_leaf, other);
    require(RemoveDirectoryW(broad_root.c_str()), "broad root cleanup failed");
    require(broad_status == Status::invalid, "broad credential root ACL accepted");
    f.no_temps();
    std::cout << "PASS independent-store CAS, hardlink/directory/junction rejection, private ACL, root pin and path bounds\n";
}
} // namespace
int wmain(int argc, wchar_t** argv) {
    try {
        require(argc == 2, "required explicit disposable output argument absent");
        require(sodium_init() >= 0, "pinned sodium initialization failed");
        const fs::path output(argv[1]);
        round_trip(output); malformed(output); atomic_failures(output); isolation(output);
        std::cout << "PASS native credential QA: no enrollment, network or authentication claim\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL native credential QA: " << error.what() << '\n';
        return 1;
    }
}
