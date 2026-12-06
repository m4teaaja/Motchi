#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr int kExpectedValue = 0x4d514346;
constexpr DWORD kChildRanInvalidTarget = 91;
constexpr DWORD kExpectedCfgFastFail = 0xc0000409;
using ProbeTarget = int (*)();

int ValidTarget() { return kExpectedValue; }

__declspec(noinline) int InvokeIndirect(ProbeTarget target) {
    return target();
}

std::wstring ModulePath() {
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) {
        return {};
    }
    return std::wstring(path.data(), length);
}

int RunInvalidChild() {
    void* page = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT,
        PAGE_EXECUTE_READWRITE | PAGE_TARGETS_INVALID);
    if (page == nullptr) {
        std::printf("CFG_PROBE_FAIL: invalid-target fixture allocation failed, win32=%lu\n", GetLastError());
        return 2;
    }

    // Synthetic x64 code returns a sentinel. The whole page remains invalid in
    // the CFG bitmap; only the owned child process will attempt this call.
    const unsigned char code[] = {0xb8, 0x46, 0x43, 0x51, 0x4d, 0xc3};
    std::memcpy(page, code, sizeof(code));
    const int value = InvokeIndirect(reinterpret_cast<ProbeTarget>(page));
    VirtualFree(page, 0, MEM_RELEASE);
    if (value == kExpectedValue) {
        std::puts("CFG_INVALID_TARGET_EXECUTED");
        return static_cast<int>(kChildRanInvalidTarget);
    }
    std::printf("CFG_PROBE_FAIL: unexpected synthetic result=%d\n", value);
    return 3;
}

bool InvalidTargetIsRejected(const std::wstring& imagePath) {
    std::wstring commandLine = L"\"" + imagePath + L"\" --cfg-invalid-child";
    std::vector<wchar_t> mutableCommandLine(commandLine.begin(), commandLine.end());
    mutableCommandLine.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(imagePath.c_str(), mutableCommandLine.data(), nullptr, nullptr, FALSE,
            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        std::printf("CFG_PROBE_FAIL: owned child creation failed, win32=%lu\n", GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, 5000);
    if (wait != WAIT_OBJECT_0) {
        const DWORD waitError = wait == WAIT_FAILED ? GetLastError() : ERROR_TIMEOUT;
        TerminateProcess(process.hProcess, 4);
        WaitForSingleObject(process.hProcess, 1000);
        CloseHandle(process.hProcess);
        std::printf("CFG_PROBE_FAIL: owned child did not terminate within 5 seconds, win32=%lu\n", waitError);
        return false;
    }
    DWORD exitCode = 0;
    const BOOL gotExitCode = GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hProcess);
    if (!gotExitCode) {
        std::printf("CFG_PROBE_FAIL: unable to read owned child exit code, win32=%lu\n", GetLastError());
        return false;
    }
    if (exitCode != kExpectedCfgFastFail) {
        std::printf("CFG_PROBE_FAIL: invalid target exit=0x%08lx, expected CFG fast-fail=0x%08lx\n",
            exitCode, kExpectedCfgFastFail);
        return false;
    }
    std::printf("PASS: owned child rejected invalid CFG target with status 0x%08lx\n", exitCode);
    return true;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring(argv[1]) == L"--cfg-invalid-child") {
        return RunInvalidChild();
    }

    PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY cfg{};
    PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY shadowStack{};
    DWORD cfgError = 0;
    DWORD cetError = 0;
    const BOOL cfgQueryOk = GetProcessMitigationPolicy(GetCurrentProcess(), ProcessControlFlowGuardPolicy,
        &cfg, sizeof(cfg));
    cfgError = cfgQueryOk ? ERROR_SUCCESS : GetLastError();
    const BOOL cetQueryOk = GetProcessMitigationPolicy(GetCurrentProcess(), ProcessUserShadowStackPolicy,
        &shadowStack, sizeof(shadowStack));
    cetError = cetQueryOk ? ERROR_SUCCESS : GetLastError();
    int registers[4]{};
    __cpuid(registers, 0);
    const bool cpuQuerySupported = static_cast<unsigned int>(registers[0]) >= 7;
    bool cpuCetShadowStack = false;
    if (cpuQuerySupported) {
        __cpuidex(registers, 7, 0);
        cpuCetShadowStack = (static_cast<unsigned int>(registers[2]) & (1u << 7)) != 0;
    }
    std::printf("CFG_POLICY_QUERY=%s error=%lu enabled=%u strict=%u\n",
        cfgQueryOk ? "PASS" : "UNAVAILABLE", cfgError, cfgQueryOk ? cfg.EnableControlFlowGuard : 0,
        cfgQueryOk ? cfg.StrictMode : 0);
    std::printf("CET_SHADOW_STACK_POLICY_QUERY=%s error=%lu enabled=%u audit=%u strict=%u block_non_cet=%u\n",
        cetQueryOk ? "PASS" : "UNAVAILABLE", cetError, cetQueryOk ? shadowStack.EnableUserShadowStack : 0,
        cetQueryOk ? shadowStack.AuditUserShadowStack : 0,
        cetQueryOk ? shadowStack.EnableUserShadowStackStrictMode : 0,
        cetQueryOk ? shadowStack.BlockNonCetBinaries : 0);
    std::printf("CPU_CET_SS=%s\n", cpuQuerySupported ? (cpuCetShadowStack ? "1" : "0") : "UNAVAILABLE");

    if (InvokeIndirect(&ValidTarget) != kExpectedValue) {
        std::puts("CFG_PROBE_FAIL: valid synthetic function pointer was rejected");
        return 1;
    }
    std::puts("PASS: valid synthetic function pointer executed");
    if (!cfgQueryOk || !cfg.EnableControlFlowGuard) {
        std::puts("BLOCKED: this process does not report CFG runtime enforcement; invalid-target execution was not attempted");
        return 77;
    }
    if (!InvalidTargetIsRejected(ModulePath())) {
        return 1;
    }
    return 0;
}
