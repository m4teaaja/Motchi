// Test-only DLL: starts a motchi::overlay::PinnedThread from inside a dynamically loaded module, so the test
// can prove the module stays loaded while the thread runs ("no unload while active") and is unloaded once the
// thread has finished. Independently authored.
#include "motchi/overlay/pinned_thread.h"

extern "C" __declspec(dllexport) DWORD motchi_test_start_pinned(HANDLE release, HANDLE bodyDone, int* pinned) {
    auto t = motchi::overlay::PinnedThread::start(
        [release, bodyDone] {
            WaitForSingleObject(release, 30000);
            SetEvent(bodyDone);
        },
        "motchi-test-pinned");
    if (pinned) *pinned = t.pinnedModule() ? 1 : 0;
    return t.valid() ? t.id() : 0;  // the handle closes here; the thread keeps running
}
