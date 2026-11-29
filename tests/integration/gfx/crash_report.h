// Test-only crash reporter for the GPU/desktop tests: an unhandled-exception filter that prints the exception
// code, faulting address, thread and a symbolized stack (DbgHelp), and writes a minidump into the evidence
// directory (build tree only, never tracked). No system or registry setting is changed. Independently authored.
#pragma once
#include "motchi/platform/win32.h"
// windows.h first
#include <dbghelp.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace motchi::gfxtest {

inline std::filesystem::path& crashDumpDir() {
    static std::filesystem::path d;
    return d;
}

inline const char* basename(const char* path) {
    if (!path) return "?";
    const char* name = path;
    for (; *path; ++path)
        if (*path == '\\' || *path == '/') name = path + 1;
    return name;
}

inline void printFrame(HANDLE process, DWORD64 addr, int index) {
    char module[MAX_PATH] = "?";
    HMODULE m = nullptr;
    DWORD64 base = 0;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(addr), &m) &&
        m) {
        char path[MAX_PATH]{};
        const DWORD n = GetModuleFileNameA(m, path, MAX_PATH);
        if (n && n < MAX_PATH) std::snprintf(module, sizeof module, "%s", basename(path));
        base = reinterpret_cast<DWORD64>(m);
    }
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256] = {};
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    DWORD64 disp = 0;
    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof line;
    DWORD lineDisp = 0;
    const bool haveSym = SymFromAddr(process, addr, &disp, sym) != FALSE;
    const bool haveLine = SymGetLineFromAddr64(process, addr, &lineDisp, &line) != FALSE;
    std::fprintf(stderr, "  #%02d %s+0x%llx %s+0x%llx %s:%lu\n", index, module,
                 static_cast<unsigned long long>(addr - base), haveSym ? sym->Name : "?",
                 static_cast<unsigned long long>(disp), haveLine ? basename(line.FileName) : "?",
                 haveLine ? line.LineNumber : 0ul);
}

inline void walkStack(HANDLE process, HANDLE thread, CONTEXT ctx) {
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = ctx.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 40; ++i) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &ctx, nullptr, SymFunctionTableAccess64,
                         SymGetModuleBase64, nullptr) ||
            frame.AddrPC.Offset == 0)
            break;
        printFrame(process, frame.AddrPC.Offset, i);
    }
}

// Prints the stack of every other thread of the process (triage of hangs and crashes; test-only).
inline void dumpOtherThreadStacks() {
    HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME);
    SymInitialize(process, nullptr, TRUE);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{};
    te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!t) continue;
        if (SuspendThread(t) != static_cast<DWORD>(-1)) {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_FULL;
            if (GetThreadContext(t, &ctx)) {
                PWSTR desc = nullptr;
                char name[64] = "";
                if (SUCCEEDED(GetThreadDescription(t, &desc)) && desc) {
                    std::snprintf(name, sizeof name, "%ls", desc);
                    LocalFree(desc);
                }
                std::fprintf(stderr, "thread %lu %s\n", te.th32ThreadID, name);
                walkStack(process, t, ctx);
            }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
    std::fflush(stderr);
}

inline LONG WINAPI crashFilter(EXCEPTION_POINTERS* ep) {
    static volatile LONG once = 0;
    if (InterlockedExchange(&once, 1) != 0) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    std::fprintf(stderr, "CRASH: exception 0x%08lX at %p on thread %lu", er->ExceptionCode, er->ExceptionAddress,
                 GetCurrentThreadId());
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        std::fprintf(stderr, " (%s 0x%llx)", er->ExceptionInformation[0] == 0 ? "read" : er->ExceptionInformation[0] == 1 ? "write" : "execute",
                     static_cast<unsigned long long>(er->ExceptionInformation[1]));
    std::fprintf(stderr, "\n");
    HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME);
    SymInitialize(process, nullptr, TRUE);
    CONTEXT ctx = *ep->ContextRecord;
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = ctx.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = ctx.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = ctx.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 48; ++i) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(), &frame, &ctx, nullptr,
                         SymFunctionTableAccess64, SymGetModuleBase64, nullptr) ||
            frame.AddrPC.Offset == 0)
            break;
        printFrame(process, frame.AddrPC.Offset, i);
    }
    if (!crashDumpDir().empty()) {
        const wchar_t* path = crashDumpDir().c_str();
        HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION mei{GetCurrentThreadId(), ep, FALSE};
            MiniDumpWriteDump(process, GetCurrentProcessId(), f,
                              static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory),
                              &mei, nullptr, nullptr);
            CloseHandle(f);
            std::fprintf(stderr, "minidump: crash-%lu.dmp\n", GetCurrentProcessId());
        }
    }
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

inline void installCrashReporter(const std::filesystem::path& dumpDir) {
    if (!dumpDir.empty())
        crashDumpDir() = dumpDir / (L"crash-" + std::to_wstring(GetCurrentProcessId()) + L".dmp");
    SetUnhandledExceptionFilter(&crashFilter);
}

}  // namespace motchi::gfxtest
