// Q06: the persistence worker (one bounded queue, explicit stop/join) and the mailbox (closed mailbox drops late
// replies) (MOD-02). Synchronisation uses latches, not sleeps, wherever order matters.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <stdexcept>
#include <thread>
#include <vector>

#include "motchi/platform/win32.h"
#include "motchi/config/persistence.h"
#include "../model/motchi_test.h"

using namespace motchi::app;

namespace {

// A one-shot gate: wait() blocks until open().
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
    bool waitFor(std::chrono::milliseconds d) {
        std::unique_lock lock(m_);
        return cv_.wait_for(lock, d, [&] { return open_; });
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    bool open_ = false;
};

}  // namespace

TEST_CASE("worker: jobs run in submission order on one thread") {
    auto w = PersistenceWorker::start();
    CHECK(w != nullptr);
    std::vector<int> order;
    std::vector<std::thread::id> threads;
    std::mutex m;
    for (int i = 0; i < 50; ++i)
        CHECK(w->submit([&, i] {
            std::lock_guard lock(m);
            order.push_back(i);
            threads.push_back(std::this_thread::get_id());
        }));
    CHECK(w->flush(5000));
    CHECK(order.size() == 50);
    for (int i = 0; i < 50; ++i) CHECK(order[static_cast<size_t>(i)] == i);
    for (const auto& id : threads) CHECK(id == threads[0] && id != std::this_thread::get_id());
    CHECK(w->executed() == 50);
    CHECK(w->stop(5000));
}

TEST_CASE("worker: the queue is bounded and rejects instead of growing") {
    auto w = PersistenceWorker::start();
    Gate hold, started;
    CHECK(w->submit([&] {
        started.open();
        hold.wait();
    }));
    started.wait();  // the worker is busy; everything below queues
    std::atomic<int> ran{0};
    for (size_t i = 0; i < PersistenceWorker::kMaxQueued; ++i) CHECK(w->submit([&] { ++ran; }));
    CHECK(!w->submit([&] { ++ran; }));  // the 65th is refused
    CHECK(!w->submit([&] { ++ran; }));
    CHECK(w->rejected() == 2);
    CHECK(!w->submit(nullptr));
    CHECK(!w->flush(20));  // still busy: flush times out instead of blocking
    hold.open();
    CHECK(w->flush(5000));
    CHECK(ran == static_cast<int>(PersistenceWorker::kMaxQueued));
    CHECK(w->submit([&] { ++ran; }));  // room again
    CHECK(w->stop(5000));
}

TEST_CASE("worker: stop closes admission, runs everything accepted, and is idempotent") {
    auto w = PersistenceWorker::start();
    Gate hold, started;
    std::atomic<int> ran{0};
    CHECK(w->submit([&] {
        started.open();
        hold.wait();
        ++ran;
    }));
    started.wait();
    for (int i = 0; i < 5; ++i) CHECK(w->submit([&] { ++ran; }));
    std::atomic<bool> stopResult{false};
    std::thread stopper([&] { stopResult = w->stop(10'000); });
    // Admission closes as soon as stop begins: poll (bounded) until the worker stops accepting.
    for (int i = 0; i < 5000 && w->accepting(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(!w->accepting());
    CHECK(!w->submit([&] { ++ran; }));  // refused while the worker is still draining
    hold.open();
    stopper.join();
    CHECK(stopResult);
    CHECK(ran == 6);  // the running job and the five accepted ones all completed; the refused one never ran
    const int final = ran;
    CHECK(!w->submit([&] { ++ran; }));
    CHECK(w->stop(100));  // second stop: same result, nothing re-run
    CHECK(ran == final);
}

TEST_CASE("worker: a stuck job makes stop report failure, and the worker stays valid until released") {
    auto w = PersistenceWorker::start();
    Gate hold, started;
    std::atomic<bool> finished{false};
    CHECK(w->submit([&] {
        started.open();
        hold.wait();
        finished = true;
    }));
    started.wait();
    CHECK(w->stopWithOutcome(50) == PersistenceWorker::StopOutcome::TimedOut);  // bounded: no thread termination
    CHECK(w->cancellationRequested());
    CHECK(!finished);
    CHECK(!w->submit([] {}));  // admission stays closed
    hold.open();
    CHECK(w->stopWithOutcome(5000) == PersistenceWorker::StopOutcome::Stopped);  // repeated stop observes clean exit
    CHECK(finished);
}

#ifdef _WIN32
namespace {

struct PipeHandles {
    HANDLE server = INVALID_HANDLE_VALUE;
    HANDLE client = INVALID_HANDLE_VALUE;
    ~PipeHandles() {
        if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
        if (server != INVALID_HANDLE_VALUE) CloseHandle(server);
    }
};

PersistenceWorker::StopOutcome stopAndQuiesce(const std::shared_ptr<PersistenceWorker>& worker) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    PersistenceWorker::StopOutcome result = PersistenceWorker::StopOutcome::TimedOut;
    do {
        result = worker->stopWithOutcome(100);
        if (result == PersistenceWorker::StopOutcome::Stopped) return result;
    } while (std::chrono::steady_clock::now() < deadline);
    return result;
}

// Preserve the worker, its captured state, and its handles until process exit if the test cannot
// establish quiescence. This is a test-process quarantine, never a production teardown path.
void quarantineUntilProcessExit(std::shared_ptr<PersistenceWorker> worker) {
    (void)new std::shared_ptr<PersistenceWorker>(std::move(worker));
}

}  // namespace

TEST_CASE("worker: Windows cancels a pending synchronous pipe read without terminating the worker") {
    const std::wstring name = L"\\\\.\\pipe\\motchi-cancel-read-" + std::to_wstring(GetCurrentProcessId());
    auto pipe = std::make_shared<PipeHandles>();
    pipe->server = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 0, 0, 0, nullptr);
    CHECK(pipe->server != INVALID_HANDLE_VALUE);
    if (pipe->server == INVALID_HANDLE_VALUE) return;
    pipe->client = CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(pipe->client != INVALID_HANDLE_VALUE);
    if (pipe->client == INVALID_HANDLE_VALUE) return;
    const BOOL readConnected = ConnectNamedPipe(pipe->server, nullptr);
    const DWORD readConnectError = readConnected ? ERROR_SUCCESS : GetLastError();
    CHECK(readConnected || readConnectError == ERROR_PIPE_CONNECTED);
    if (!readConnected && readConnectError != ERROR_PIPE_CONNECTED) return;
    auto worker = PersistenceWorker::start();
    CHECK(worker != nullptr);
    if (!worker) return;
    auto error = std::make_shared<std::atomic<DWORD>>(ERROR_SUCCESS);
    auto entered = std::make_shared<Gate>();
    CHECK(worker->submit([pipe, error, entered] {
        char byte = 0;
        DWORD read = 0;
        entered->open();
        if (!ReadFile(pipe->server, &byte, 1, &read, nullptr)) *error = GetLastError();
    }));
    if (!entered->waitFor(std::chrono::seconds(2))) {
        CHECK(false);
        if (stopAndQuiesce(worker) != PersistenceWorker::StopOutcome::Stopped) quarantineUntilProcessExit(std::move(worker));
        return;
    }
    CHECK(worker->stopWithOutcome(100) == PersistenceWorker::StopOutcome::TimedOut);
    CHECK(worker->cancellationRequested());
    if (stopAndQuiesce(worker) != PersistenceWorker::StopOutcome::Stopped) {
        CHECK(false);
        quarantineUntilProcessExit(std::move(worker));
        return;
    }
    CHECK(*error == ERROR_OPERATION_ABORTED);
}

TEST_CASE("worker: Windows cancels a blocked synchronous pipe write and repeated stop stays safe") {
    const std::wstring name = L"\\\\.\\pipe\\motchi-cancel-write-" + std::to_wstring(GetCurrentProcessId());
    auto pipe = std::make_shared<PipeHandles>();
    pipe->server = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 0, 0, 0, nullptr);
    CHECK(pipe->server != INVALID_HANDLE_VALUE);
    if (pipe->server == INVALID_HANDLE_VALUE) return;
    pipe->client = CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(pipe->client != INVALID_HANDLE_VALUE);
    if (pipe->client == INVALID_HANDLE_VALUE) return;
    const BOOL writeConnected = ConnectNamedPipe(pipe->server, nullptr);
    const DWORD writeConnectError = writeConnected ? ERROR_SUCCESS : GetLastError();
    CHECK(writeConnected || writeConnectError == ERROR_PIPE_CONNECTED);
    if (!writeConnected && writeConnectError != ERROR_PIPE_CONNECTED) return;
    auto worker = PersistenceWorker::start();
    CHECK(worker != nullptr);
    if (!worker) return;
    auto error = std::make_shared<std::atomic<DWORD>>(ERROR_SUCCESS);
    auto entered = std::make_shared<Gate>();
    CHECK(worker->submit([pipe, error, entered] {
        std::string bytes(16u * 1024u * 1024u, 'x');
        DWORD written = 0;
        entered->open();
        if (!WriteFile(pipe->client, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr))
            *error = GetLastError();
    }));
    if (!entered->waitFor(std::chrono::seconds(2))) {
        CHECK(false);
        if (stopAndQuiesce(worker) != PersistenceWorker::StopOutcome::Stopped) quarantineUntilProcessExit(std::move(worker));
        return;
    }
    CHECK(worker->stopWithOutcome(100) == PersistenceWorker::StopOutcome::TimedOut);
    if (stopAndQuiesce(worker) != PersistenceWorker::StopOutcome::Stopped) {
        CHECK(false);
        quarantineUntilProcessExit(std::move(worker));
        return;
    }
    CHECK(*error == ERROR_OPERATION_ABORTED);
}
#endif

TEST_CASE("worker: destroying a worker joins it after the accepted jobs ran") {
    std::atomic<int> ran{0};
    {
        auto w = PersistenceWorker::start();
        for (int i = 0; i < 20; ++i) CHECK(w->submit([&] { ++ran; }));
    }  // no stop() call: the destructor requests stop and joins
    CHECK(ran == 20);
}

TEST_CASE("worker: a throwing job does not kill the worker") {
    auto w = PersistenceWorker::start();
    std::atomic<int> ran{0};
    CHECK(w->submit([] { throw 5; }));
    CHECK(w->submit([] { throw std::runtime_error("boom"); }));
    CHECK(w->submit([&] { ++ran; }));
    CHECK(w->flush(5000) && ran == 1 && w->executed() == 3);
    CHECK(w->stop(1000));
}

TEST_CASE("mailbox: posts run on the draining thread in order; bounded") {
    Mailbox box;
    std::vector<int> got;
    std::thread::id drained;
    for (int i = 0; i < 5; ++i) CHECK(box.post([&, i] {
        got.push_back(i);
        drained = std::this_thread::get_id();
    }));
    CHECK(got.empty());
    CHECK(box.drain() == 5);
    CHECK(got == (std::vector<int>{0, 1, 2, 3, 4}) && drained == std::this_thread::get_id());
    CHECK(box.drain() == 0);

    for (size_t i = 0; i < Mailbox::kMaxPending; ++i) CHECK(box.post([] {}));
    CHECK(!box.post([] {}));  // full: dropped, never queued
    CHECK(box.dropped() == 1);
    CHECK(box.drain() == Mailbox::kMaxPending);
}

TEST_CASE("mailbox: a closed mailbox drops late replies and never wakes again") {
    std::atomic<int> wakes{0};
    Mailbox box([&] { ++wakes; });
    int delivered = 0;
    CHECK(box.post([&] { ++delivered; }));
    CHECK(wakes == 1);
    box.close();
    CHECK(box.closed());
    CHECK(!box.post([&] { ++delivered; }));  // late reply from a job that outlived its owner
    CHECK(wakes == 1);                        // no wake after close
    CHECK(box.drain() == 0 && delivered == 0);  // even the item queued before close is discarded
    box.close();                               // idempotent
}

TEST_CASE("mailbox: close waits for a wake call that is already running") {
    Gate inWake, releaseWake;
    std::atomic<bool> wakeFinished{false};
    Mailbox box([&] {
        inWake.open();
        releaseWake.wait();
        wakeFinished = true;
    });
    std::thread poster([&] { (void)box.post([] {}); });
    inWake.wait();  // a worker is inside the wake callback right now
    std::atomic<bool> closed{false};
    std::thread closer([&] {
        box.close();
        closed = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK(!closed);
    releaseWake.open();
    closer.join();
    poster.join();
    CHECK(closed && wakeFinished);  // after close() returns, the owner may be destroyed safely
}

TEST_CASE("mailbox: closing from inside a drained item drops the rest") {
    Mailbox box;
    int ran = 0;
    CHECK(box.post([&] {
        ++ran;
        box.close();
    }));
    CHECK(box.post([&] { ++ran; }));
    CHECK(box.drain() == 1 && ran == 1);
    CHECK(!box.post([&] { ++ran; }));
}

TEST_CASE("mailbox: a throwing wake callback cannot wedge close") {
    Mailbox box([] { throw 1; });
    CHECK(box.post([] {}));
    box.close();  // returns
    CHECK(box.closed());
}

MOTCHI_TEST_MAIN()
