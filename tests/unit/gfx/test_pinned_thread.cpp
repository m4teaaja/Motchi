// Tests for motchi/overlay/pinned_thread.h: thread start/join in the executable, and the module pin of a
// thread started from a DLL (the DLL is not unloaded by FreeLibrary while its thread runs). Independently
// authored.
#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>

#include "gfx_test.h"
#include "motchi/overlay/pinned_thread.h"

using motchi::overlay::PinnedThread;

namespace {
std::wstring siblingPath(const wchar_t* file) {
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe, n);
    return p.substr(0, p.find_last_of(L'\\') + 1) + file;
}
}  // namespace

TEST_CASE("pinned thread in the executable: runs, is named, joins, takes no module pin") {
    std::atomic<int> ran{0};
    std::wstring name;
    PinnedThread t = PinnedThread::start(
        [&] {
            ++ran;
            PWSTR desc = nullptr;
            if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &desc)) && desc) {
                name = desc;
                LocalFree(desc);
            }
        },
        "motchi-overlay");
    REQUIRE(t.valid());
    CHECK(t.id() != 0);
    CHECK(!t.pinnedModule());
    CHECK(t.join(5000));
    CHECK(t.exited());
    CHECK(ran == 1);
    CHECK(name == L"motchi-overlay");
}

TEST_CASE("pinned thread: exceptions stay inside the thread and captures are released") {
    auto witness = std::make_shared<int>(7);
    std::weak_ptr<int> weak = witness;
    PinnedThread t = PinnedThread::start([w = std::move(witness)] { throw std::runtime_error("boom"); }, "t");
    REQUIRE(t.valid());
    CHECK(t.join(5000));
    CHECK(weak.expired());
    CHECK(PinnedThread{}.exited() && PinnedThread{}.join(0));
}

TEST_CASE("pinned thread in a DLL: FreeLibrary does not unload the module while the thread runs") {
    const std::wstring dll = siblingPath(L"test_gfx_pinned_module.dll");
    HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
    REQUIRE(m != nullptr);
    using StartFn = DWORD (*)(HANDLE, HANDLE, int*);
    auto start = reinterpret_cast<StartFn>(GetProcAddress(m, "motchi_test_start_pinned"));
    REQUIRE(start != nullptr);
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    int pinned = 0;
    const DWORD id = start(release, done, &pinned);
    REQUIRE(id != 0);
    CHECK(pinned == 1);
    HANDLE th = OpenThread(SYNCHRONIZE, FALSE, id);
    REQUIRE(th != nullptr);
    FreeLibrary(m);  // the host's reference is gone...
    CHECK(GetModuleHandleW(L"test_gfx_pinned_module.dll") != nullptr);  // ...but the running thread pins it
    Sleep(50);
    CHECK(GetModuleHandleW(L"test_gfx_pinned_module.dll") != nullptr);
    SetEvent(release);
    CHECK(WaitForSingleObject(done, 5000) == WAIT_OBJECT_0);
    CHECK(WaitForSingleObject(th, 5000) == WAIT_OBJECT_0);
    CHECK(GetModuleHandleW(L"test_gfx_pinned_module.dll") == nullptr);  // unloaded after the thread finished
    CloseHandle(th);
    CloseHandle(release);
    CloseHandle(done);
}

MOTCHI_GFX_TEST_MAIN()
