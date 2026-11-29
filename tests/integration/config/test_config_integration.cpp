// Q06 (integration): the configuration store with a real persistence worker thread, a mailbox, the real file
// system and a second process. Coalescing, snapshot order, write arbitration, stop/join, late replies and
// interrupted writes under concurrency (MOD-02). Latches, not sleeps, order the interesting events.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "motchi/config/config_store.h"
#include "../../unit/model/motchi_test.h"
#include "../../unit/config/test_support.h"

using namespace motchi;
using namespace motchi::app;
using namespace motchi::test;

namespace {

class Gate {
public:
    void open() {
        {
            std::lock_guard lock(m_);
            open_ = true;
        }
        cv_.notify_all();
    }
    void wait() {
        std::unique_lock lock(m_);
        cv_.wait(lock, [&] { return open_; });
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    bool open_ = false;
};

struct Reg {
    ModuleRegistry r;
    GuiState gui;
    Reg() { registerModules(r, {}); }
    NumberSetting& count() { return *static_cast<NumberSetting*>(r.findSetting("sliders", "count")); }
    [[nodiscard]] json::Value snap() const { return ConfigStore::snapshot(r, gui); }
};

int countIn(const fs::path& root) {
    ModuleRegistry r;
    GuiState g;
    registerModules(r, {});
    ConfigStore store(rootOf(root), nullptr, nullptr, nullptr);
    if (store.load(r, g) != LoadResult::Loaded) return -1;
    return static_cast<int>(static_cast<NumberSetting*>(r.findSetting("sliders", "count"))->value());
}

// Parks the worker inside a job until the gate opens, so everything submitted next queues behind it.
void blockWorker(PersistenceWorker& w, Gate& hold) {
    Gate started;
    CHECK(w.submit([&] {
        started.open();
        hold.wait();
    }));
    started.wait();
}

int childMain(const char* root) {
    ConfigStore store(rootOf(root), nullptr, nullptr, nullptr);
    if (!store.writable()) return 2;
    Reg reg;
    reg.count().set(33);
    return store.writeNow(reg.snap()) ? 0 : 3;
}

int runChild(const fs::path& root) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --child \"" + root.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return -100;
    DWORD code = 99;
    if (WaitForSingleObject(pi.hProcess, 30'000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 98);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}

}  // namespace

TEST_CASE("coalescing: snapshots queued behind a busy worker collapse into one write") {
    TempDir t("c1");
    auto worker = PersistenceWorker::start();
    auto mailbox = std::make_shared<Mailbox>();
    ConfigStore store(rootOf(t.root()), worker, mailbox);
    Reg reg;
    Gate hold;
    blockWorker(*worker, hold);

    int ok = 0, bad = 0;
    for (int i = 1; i <= 100; ++i) {
        reg.count().set(i % 65);
        store.saveAsync(reg.snap(), [&](bool r) { (r ? ok : bad)++; });
    }
    CHECK(!fileExists(t.root() / "config.json"));  // nothing written while the worker is busy
    hold.open();
    CHECK(worker->flush(10'000));
    CHECK(store.savesWritten() == 1 && store.savesCoalesced() == 99);
    CHECK(worker->executed() == 2);  // the blocker and exactly one save job
    CHECK(countIn(t.root()) == 100 % 65);
    CHECK(!fileExists(t.root() / "config.json.bak"));  // intermediate states never reached the disk

    CHECK(mailbox->drain() == 1);  // all completions arrive as one owner-thread delivery
    CHECK(ok == 64 && bad == 0);   // bounded waiters: the newest 64 callbacks hear the shared result
    CHECK(worker->stop(5000));
}

TEST_CASE("coalescing: rapid changes under load write the newest state and account for every snapshot") {
    TempDir t("c2");
    auto worker = PersistenceWorker::start();
    auto mailbox = std::make_shared<Mailbox>();
    ConfigStore store(rootOf(t.root()), worker, mailbox);
    Reg reg;
    for (int i = 1; i <= 500; ++i) {
        reg.count().set(i % 65);
        store.saveAsync(reg.snap());
    }
    CHECK(worker->flush(20'000));
    CHECK(store.savesWritten() >= 1);
    CHECK(store.savesWritten() + store.savesCoalesced() == 500);  // every snapshot was written or superseded
    CHECK(countIn(t.root()) == 500 % 65);
    for (const auto& n : fileNames(t.root())) CHECK(!config::isTempFileName(n));
    CHECK(worker->stop(5000));
}

TEST_CASE("shutdown: stop writes the pending snapshot and delivers its result") {
    TempDir t("c3");
    auto worker = PersistenceWorker::start();
    auto mailbox = std::make_shared<Mailbox>();
    ConfigStore store(rootOf(t.root()), worker, mailbox);
    Reg reg;
    Gate hold;
    blockWorker(*worker, hold);
    reg.count().set(42);
    bool result = false, called = false;
    store.saveAsync(reg.snap(), [&](bool r) {
        result = r;
        called = true;
    });
    std::thread opener([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        hold.open();
    });
    CHECK(worker->stop(10'000));  // flushes the outstanding save, then ends the thread
    opener.join();
    CHECK(countIn(t.root()) == 42);
    CHECK(mailbox->drain() == 1 && called && result);

    // After stop the worker refuses work: the save reports failure, and the owner can still flush synchronously.
    reg.count().set(43);
    bool lateResult = true;
    store.saveAsync(reg.snap(), [&](bool r) { lateResult = r; });
    CHECK(mailbox->drain() == 1 && !lateResult && store.status() == StoreStatus::WorkerUnavailable);
    CHECK(countIn(t.root()) == 42);
    CHECK(store.writeNow(reg.snap()) && countIn(t.root()) == 43);
}

TEST_CASE("late replies: a mailbox closed before the worker finishes drops the result, the write still lands") {
    TempDir t("c4");
    auto worker = PersistenceWorker::start();
    auto mailbox = std::make_shared<Mailbox>();
    ConfigStore store(rootOf(t.root()), worker, mailbox);
    Reg reg;
    Gate hold;
    blockWorker(*worker, hold);
    reg.count().set(9);
    std::atomic<int> called{0};
    store.saveAsync(reg.snap(), [&](bool) { ++called; });
    mailbox->close();  // the owner is gone before the write completes
    hold.open();
    CHECK(worker->flush(10'000));
    CHECK(called == 0 && mailbox->drain() == 0);
    CHECK(mailbox->dropped() >= 1);
    CHECK(countIn(t.root()) == 9);
    CHECK(worker->stop(5000));
}

TEST_CASE("snapshot order: a newer synchronous write is never overwritten by an older queued snapshot") {
    TempDir t("c5");
    auto worker = PersistenceWorker::start();
    auto mailbox = std::make_shared<Mailbox>();
    ConfigStore store(rootOf(t.root()), worker, mailbox);
    Reg reg;
    Gate hold;
    blockWorker(*worker, hold);

    reg.count().set(1);
    bool older = false;
    store.saveAsync(reg.snap(), [&](bool r) { older = r; });  // queued first, runs last
    reg.count().set(2);
    CHECK(store.writeNow(reg.snap()));  // written now, from the owner thread
    CHECK(countIn(t.root()) == 2);
    hold.open();
    CHECK(worker->flush(10'000));
    CHECK(countIn(t.root()) == 2);  // the stale queued snapshot was skipped, not applied after the newer one
    CHECK(mailbox->drain() == 1 && older);  // and its owner is told the state is persisted
    CHECK(store.savesWritten() == 1);

    // The reverse order behaves as expected: a later snapshot wins.
    reg.count().set(3);
    store.saveAsync(reg.snap());
    CHECK(worker->flush(10'000));
    CHECK(countIn(t.root()) == 3);
    CHECK(worker->stop(5000));
}

TEST_CASE("arbitration: concurrent writers in one process never tear the file or leave temporaries") {
    TempDir t("c6");
    auto worker = PersistenceWorker::start();
    auto mailbox = std::make_shared<Mailbox>();
    ConfigStore store(rootOf(t.root()), worker, mailbox);
    constexpr int kThreads = 4, kPerThread = 40;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    for (int th = 0; th < kThreads; ++th)
        threads.emplace_back([&, th] {
            Reg reg;
            for (int i = 0; i < kPerThread; ++i) {
                reg.count().set(th * 10 + (i % 10));
                if (i % 2 == 0) {
                    if (!store.writeNow(reg.snap())) ++failures;
                } else {
                    store.saveAsync(reg.snap());
                }
            }
        });
    std::atomic<bool> stop{false};
    std::atomic<int> torn{0};
    std::thread reader([&] {  // a concurrent reader sees only complete documents
        while (!stop) {
            std::string text;
            if (config::defaultFileSystem()->readFile(t.root() / "config.json", config::kMaxConfigBytes, text, false).ok())
                if (config::parseVersioned(text).status != config::FileStatus::Ok) ++torn;
        }
    });
    for (auto& th : threads) th.join();
    CHECK(worker->flush(20'000));
    stop = true;
    reader.join();
    CHECK(failures == 0 && torn == 0);
    CHECK(countIn(t.root()) >= 0);
    const int finalCount = countIn(t.root());
    CHECK(finalCount >= 0 && finalCount < 40);
    for (const auto& n : fileNames(t.root())) CHECK(!config::isTempFileName(n));
    CHECK(config::parseVersioned(readAll(t.root() / "config.json.bak")).status == config::FileStatus::Ok);
    CHECK(worker->stop(5000));
}

TEST_CASE("arbitration: a second process cannot write while this one holds the root, and can after") {
    TempDir t("c7");
    auto holder = std::make_unique<ConfigStore>(rootOf(t.root()));
    CHECK(holder->writable());
    Reg reg;
    reg.count().set(5);
    CHECK(holder->writeNow(reg.snap()));
    CHECK(runChild(t.root()) == 2);  // the child sees WriterBusy and does not touch the files
    CHECK(countIn(t.root()) == 5);
    holder.reset();
    CHECK(runChild(t.root()) == 0);  // the lock died with its owner
    CHECK(countIn(t.root()) == 33);
    CHECK(fileNames(t.root()) == (std::vector<std::string>{"config.json", "config.json.bak"}));
}

TEST_CASE("interrupted writes under the worker: failures are reported, files stay valid, the next save recovers") {
    TempDir t("c8");
    auto worker = PersistenceWorker::start();
    auto mailbox = std::make_shared<Mailbox>();
    auto fault = std::make_shared<FaultFs>();
    config::AtomicWriteOptions fast;
    fast.retryDelayMs = 0;
    ConfigStore store(rootOf(t.root()), worker, mailbox, fault, fast);
    Reg reg;
    reg.count().set(1);
    bool first = false;
    store.saveAsync(reg.snap(), [&](bool r) { first = r; });
    CHECK(worker->flush(10'000) && mailbox->drain() == 1 && first);

    fault->add({Op::Replace, 0, 1, config::IoCode::Other});
    reg.count().set(2);
    bool second = true;
    store.saveAsync(reg.snap(), [&](bool r) { second = r; });
    CHECK(worker->flush(10'000) && mailbox->drain() == 1 && !second);
    CHECK(store.status() == StoreStatus::IoError);
    CHECK(countIn(t.root()) == 1);  // previous state intact
    for (const auto& n : fileNames(t.root())) CHECK(!config::isTempFileName(n));

    bool third = false;
    store.saveAsync(reg.snap(), [&](bool r) { third = r; });
    CHECK(worker->flush(10'000) && mailbox->drain() == 1 && third);
    CHECK(countIn(t.root()) == 2 && store.status() == StoreStatus::Ok);
    CHECK(worker->stop(5000));
}

TEST_CASE("asynchronous load: the file is read on the worker and applied on the owner thread") {
    TempDir t("c9");
    {
        ConfigStore writer(rootOf(t.root()));
        Reg reg;
        reg.count().set(21);
        CHECK(writer.writeNow(reg.snap()));
    }
    auto worker = PersistenceWorker::start();
    std::mutex m;
    std::condition_variable cv;
    bool woke = false;
    auto mailbox = std::make_shared<Mailbox>([&] {
        {
            std::lock_guard lock(m);
            woke = true;
        }
        cv.notify_all();
    });
    ConfigStore store(rootOf(t.root()), worker, mailbox);
    Reg reg;
    LoadResult result = LoadResult::Missing;
    std::thread::id appliedOn;
    store.readAsync([&](LoadedConfig loaded) {
        appliedOn = std::this_thread::get_id();
        result = store.apply(loaded, reg.r, reg.gui);
    });
    {
        std::unique_lock lock(m);
        CHECK(cv.wait_for(lock, std::chrono::seconds(10), [&] { return woke; }));  // the wake callback fired
    }
    CHECK(reg.count().value() == 12);  // nothing applied until the owner drains
    CHECK(mailbox->drain() == 1);
    CHECK(result == LoadResult::Loaded && reg.count().value() == 21 && appliedOn == std::this_thread::get_id());
    CHECK(worker->stop(5000));
}

TEST_CASE("preset operations queue behind each other and complete in order before stop returns") {
    TempDir t("c10");
    auto worker = PersistenceWorker::start();
    auto mailbox = std::make_shared<Mailbox>();
    ConfigStore store(rootOf(t.root()), worker, mailbox);
    Reg reg;
    reg.count().set(8);
    Gate hold;
    blockWorker(*worker, hold);
    std::vector<std::string> events;
    store.savePresetAsync("A", reg.r, [&](bool ok) { events.push_back(ok ? "save A" : "save A failed"); });
    store.listPresetsAsync([&](std::vector<std::string> l) { events.push_back("list " + std::to_string(l.size())); });
    store.deletePresetAsync("A", [&](bool ok) { events.push_back(ok ? "delete A" : "delete A failed"); });
    store.listPresetsAsync([&](std::vector<std::string> l) { events.push_back("list " + std::to_string(l.size())); });
    hold.open();
    CHECK(worker->stop(10'000));
    CHECK(mailbox->drain() == 4);
    CHECK(events == (std::vector<std::string>{"save A", "list 1", "delete A", "list 0"}));
    CHECK(fileExists(t.root() / "presets" / "A.json.bak"));
}

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[1]) == "--child") return childMain(argv[2]);
    return motchi::test::runAll();
}
