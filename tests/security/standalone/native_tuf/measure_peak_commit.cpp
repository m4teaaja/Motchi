#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstddef>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

int win32Failure(const char* operation) {
    const DWORD error = GetLastError();
    std::cerr << operation << " failed, Win32 error " << error << '\n';
    return 1;
}

} // namespace

// Standalone S09 measurement tool. The child is the existing aggregate comparator.
int wmain(int argc, wchar_t** argv) {
    if (argc != 4 || !std::filesystem::path(argv[1]).is_absolute()
        || std::filesystem::path(argv[1]).filename() != L"native_tuf_profile_test.exe") {
        std::cerr << "usage: measure_peak_commit.exe <absolute native_tuf_profile_test.exe> <request file> <new response file>\n";
        return 2;
    }

    Handle job(CreateJobObjectW(nullptr, nullptr), CloseHandle);
    if (!job) return win32Failure("CreateJobObjectW");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        return win32Failure("SetInformationJobObject");
    }

    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    HANDLE inputFile = CreateFileW(argv[2], GENERIC_READ, FILE_SHARE_READ, &inheritable,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (inputFile == INVALID_HANDLE_VALUE) return win32Failure("CreateFileW(request)");
    Handle input(inputFile, CloseHandle);
    HANDLE outputFile = CreateFileW(argv[3], GENERIC_WRITE, 0, &inheritable,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (outputFile == INVALID_HANDLE_VALUE) return win32Failure("CreateFileW(response)");
    Handle output(outputFile, CloseHandle);

    SIZE_T bytes = 0;
    if (InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes)
        || GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0) {
        return win32Failure("InitializeProcThreadAttributeList(size)");
    }
    std::vector<std::byte> storage(bytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 2, 0, &bytes)) {
        return win32Failure("InitializeProcThreadAttributeList");
    }
    HANDLE jobHandle = job.get();
    HANDLE inheritedHandles[]{input.get(), output.get()};
    const std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, decltype(&DeleteProcThreadAttributeList)>
        attributeList(attributes, DeleteProcThreadAttributeList);
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
            &jobHandle, sizeof(jobHandle), nullptr, nullptr)) {
        return win32Failure("UpdateProcThreadAttribute(job list)");
    }
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            inheritedHandles, sizeof(inheritedHandles), nullptr, nullptr)) {
        return win32Failure("UpdateProcThreadAttribute(handle list)");
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.get();
    startup.StartupInfo.hStdOutput = output.get();
    startup.StartupInfo.hStdError = output.get();
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION processInfo{};
    std::wstring commandLine = L"\"" + std::wstring(argv[1]) + L"\" --aggregate-work";
    if (!CreateProcessW(argv[1], commandLine.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT,
            nullptr, nullptr, &startup.StartupInfo, &processInfo)) {
        return win32Failure("CreateProcessW");
    }
    const Handle process(processInfo.hProcess, CloseHandle);
    const Handle initialThread(processInfo.hThread, CloseHandle);

    const DWORD wait = WaitForSingleObject(process.get(), 30'000);
    if (wait == WAIT_TIMEOUT) {
        std::cerr << "aggregate comparator timed out\n";
        return 1;
    }
    if (wait != WAIT_OBJECT_0) return win32Failure("WaitForSingleObject");
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(process.get(), &exitCode)) return win32Failure("GetExitCodeProcess");
    if (exitCode != 0) {
        std::cerr << "aggregate comparator exit " << exitCode << '\n';
        return 1;
    }

    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
    if (!QueryInformationJobObject(job.get(), JobObjectBasicAccountingInformation, &accounting,
            sizeof(accounting), nullptr)) {
        return win32Failure("QueryInformationJobObject(accounting)");
    }
    if (accounting.TotalProcesses != 1 || accounting.ActiveProcesses != 0) {
        std::cerr << "expected exactly one completed process in the job\n";
        return 1;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION peak{};
    if (!QueryInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &peak, sizeof(peak), nullptr)) {
        return win32Failure("QueryInformationJobObject(peak)");
    }
    if (peak.PeakProcessMemoryUsed == 0) {
        std::cerr << "Windows reported an empty process memory peak\n";
        return 1;
    }
    std::cout << peak.PeakProcessMemoryUsed << '\n';
    return 0;
}
