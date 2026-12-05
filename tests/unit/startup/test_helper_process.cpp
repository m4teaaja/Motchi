#include "motchi/startup/launch/helper_process.h"
#include "motchi_helper_identity.h"

#include <array>
#include <string>

int main() {
    using namespace motchi::startup;
    using namespace motchi::startup::launch;

    const uint64_t start = GetTickCount64();
    StartupLaunchContext context{};
    context.hostEpochStartMs = start;
    context.hostDeadlineMs = start + 30'000;
    context.pairId = 0x4d54535000000017ull;
    context.generation = 1;
    context.profile = 1;
    context.nonce = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

    std::array<wchar_t, 32768> module{};
    const DWORD moduleLength = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (moduleLength == 0 || moduleLength >= module.size()) return 10;
    std::wstring helperPath(module.data(), moduleLength);
    const size_t slash = helperPath.find_last_of(L'\\');
    if (slash == std::wstring::npos) return 11;
    helperPath.resize(slash + 1);
    helperPath += L"motchi_provisioner.exe";
    VerifiedImagePin image;
    if (!VerifiedImagePin::openFixedImage(helperPath, kMotchiHelperSHA256, kMotchiHelperLength, image)) return 12;

    PipeV2Reader reader(context.pairId);
    Cancellation cancellation;
    HelperProcess process;
    if (!process.start(context, reader, cancellation)) return 1;
    const auto pair = reader.receipt();
    if (pair.id != context.pairId || pair.major != MOTCHI_SP_V2_MAJOR || pair.helloSequence != 1 ||
        pair.firstOperationGeneration != 1 || process.processId() == 0) {
        (void)process.terminate();
        return 2;
    }
    (void)process.terminate();
    return process.running() ? 3 : 0;
}
