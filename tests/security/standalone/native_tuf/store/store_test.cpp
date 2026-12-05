#include "store.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>

#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

using namespace motchi::native_tuf::store;

namespace {
bool protectedObject(const std::filesystem::path& path, bool directory) {
    if(directory) std::filesystem::create_directories(path);
    HANDLE token{};
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
    DWORD size{}; GetTokenInformation(token,TokenUser,nullptr,0,&size);
    std::vector<std::uint8_t> userBytes(size);
    if(size==0||!GetTokenInformation(token,TokenUser,userBytes.data(),size,&size)) { CloseHandle(token); return false; }
    CloseHandle(token);
    std::array<std::uint8_t,SECURITY_MAX_SID_SIZE> systemBytes{};
    DWORD systemSize=static_cast<DWORD>(systemBytes.size());
    if(!CreateWellKnownSid(WinLocalSystemSid,nullptr,systemBytes.data(),&systemSize)) return false;
    auto* user=reinterpret_cast<TOKEN_USER*>(userBytes.data())->User.Sid;
    EXPLICIT_ACCESSW entries[2]{};
    for(auto& entry:entries) { entry.grfAccessPermissions=FILE_ALL_ACCESS; entry.grfAccessMode=SET_ACCESS; entry.grfInheritance=NO_INHERITANCE; entry.Trustee.TrusteeForm=TRUSTEE_IS_SID; entry.Trustee.TrusteeType=TRUSTEE_IS_USER; }
    entries[0].Trustee.ptstrName=static_cast<LPWSTR>(user);
    entries[1].Trustee.ptstrName=reinterpret_cast<LPWSTR>(systemBytes.data());
    PACL acl{}; if(SetEntriesInAclW(2,entries,nullptr,&acl)!=ERROR_SUCCESS) return false;
    const DWORD result=SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()),SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,nullptr,nullptr,acl,nullptr);
    LocalFree(acl);
    return result==ERROR_SUCCESS;
}
bool protectedDirectory(const std::filesystem::path& path) { return protectedObject(path,true); }
bool writeProtectedFile(const std::filesystem::path& path, const std::string& bytes) {
    { std::ofstream output(path,std::ios::binary); if(!output.write(bytes.data(),static_cast<std::streamsize>(bytes.size()))) return false; }
    return protectedObject(path,false);
}
std::filesystem::path newDirectory(unsigned id) {
    return std::filesystem::current_path()/L"out"/L"native-tuf-store"/L"store-tests"/(L"case-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(id));
}
PublishOptions optionsFor(std::function<bool(Boundary)> inject={}) {
    return {std::chrono::steady_clock::now()+std::chrono::seconds(2),[]{return false;},[]{return true;},[]{return false;},
        [](const std::optional<std::vector<std::uint8_t>>&) { return std::optional<Failure>{}; },std::move(inject)};
}
bool expectedFailure(const Result<Published>& result,Category category) {
    return result.failure && result.failure->category==category && !result.value;
}
constexpr std::string_view oldRecord="ordinary-record-v1\npayload=old-complete\noffer=disabled\nactivation=disabled\n";
constexpr std::string_view newRecord="ordinary-record-v1\npayload=new-complete\noffer=disabled\nactivation=disabled\n";
constexpr DWORD writerKillCode=91;
constexpr DWORD readerTimeoutMs=10000;
constexpr DWORD writerWaitMs=10000;
// Owns a proc-thread attribute list; the list is deleted on every exit path.
struct AttributeList final {
    std::vector<std::uint8_t> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list{nullptr};
    AttributeList()=default; AttributeList(const AttributeList&)=delete; AttributeList& operator=(const AttributeList&)=delete;
    ~AttributeList() { if(list) DeleteProcThreadAttributeList(list); }
};
// Every child runs in a kill-on-close job, so a dead parent cannot leave an orphan.
struct Process final {
    HANDLE job{nullptr};
    HANDLE process{INVALID_HANDLE_VALUE};
    HANDLE thread{INVALID_HANDLE_VALUE};
    ~Process() {
        if(job) CloseHandle(job);  // kill-on-close terminates any surviving child
        if(thread!=INVALID_HANDLE_VALUE) CloseHandle(thread);
        if(process!=INVALID_HANDLE_VALUE) CloseHandle(process);
    }
    Process()=default; Process(const Process&)=delete; Process& operator=(const Process&)=delete;
    bool start(const std::wstring& command) {
        job=CreateJobObjectW(nullptr,nullptr);
        if(!job) return false;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if(!SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) return false;
        // The job-list attribute places the suspended child in the job at creation, so no
        // window exists in which a live child sits outside the job. Any setup failure fails closed.
        AttributeList attributes;
        SIZE_T attributeBytes=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&attributeBytes);  // reports the size; fails by design
        if(attributeBytes==0) return false;
        attributes.storage.resize(attributeBytes);
        attributes.list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.storage.data());
        if(!InitializeProcThreadAttributeList(attributes.list,1,0,&attributeBytes)) { attributes.list=nullptr; return false; }
        HANDLE jobList[1]{job};  // must stay alive until CreateProcessW returns
        if(!UpdateProcThreadAttribute(attributes.list,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,jobList,sizeof(jobList),nullptr,nullptr)) return false;
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb=sizeof(startup); startup.StartupInfo.dwFlags=STARTF_USESHOWWINDOW; startup.StartupInfo.wShowWindow=SW_HIDE;
        startup.lpAttributeList=attributes.list;
        PROCESS_INFORMATION info{}; std::vector<wchar_t> mutableCommand(command.begin(),command.end()); mutableCommand.push_back(L'\0');
        // Handle inheritance stays disabled, as before. Suspended start: the child runs no code until resumed.
        if(!CreateProcessW(nullptr,mutableCommand.data(),nullptr,nullptr,FALSE,
            CREATE_NO_WINDOW|CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT,nullptr,nullptr,&startup.StartupInfo,&info)) return false;
        process=info.hProcess; thread=info.hThread;
        return ResumeThread(thread)!=static_cast<DWORD>(-1);
    }
    // Succeeds only when the process was alive, TerminateProcess succeeded, it exited
    // within the bound, and its exit code is exactly the injected one.
    bool terminateVerified(DWORD code, DWORD& exitCode) {
        if(process==INVALID_HANDLE_VALUE) return false;
        if(WaitForSingleObject(process,0)==WAIT_OBJECT_0) { GetExitCodeProcess(process,&exitCode); return false; }
        if(!TerminateProcess(process,code)) return false;
        if(WaitForSingleObject(process,5000)!=WAIT_OBJECT_0) return false;
        if(!GetExitCodeProcess(process,&exitCode)) return false;
        return exitCode==code;
    }
};
struct DirectoryCleanup final {
    std::filesystem::path path;
    ~DirectoryCleanup() { std::error_code ignored; std::filesystem::remove_all(path,ignored); }
};
std::wstring quote(const std::wstring& value) { return L"\""+value+L"\""; }
std::wstring executablePath() { std::vector<wchar_t> path(32768); const DWORD n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size())); return n&&n<path.size()?std::wstring(path.data(),n):std::wstring{}; }
// Writer exit codes: 20 setup, 21 publish failed, 22 published. A parked writer never
// exits by itself; only the parent's TerminateProcess(91) ends it, so 91 is the sole kill proof.
// Reader exit codes: 40 exact old record, 41 exact new record, 30 other record,
// 31 Publish did not stop at the locked validator, 19 bad arguments.
constexpr DWORD readerOldCode=40;
constexpr DWORD readerNewCode=41;
// Marker reader exit codes: 50 absent, 51 exact intended marker, 30 anything else, 31 validator not reached.
constexpr DWORD readerAbsentCode=50;
constexpr DWORD readerIntendedCode=51;
constexpr std::string_view markerIntended="enrollment-marker-v1\npayload=complete\n";
int childMain(int argc,wchar_t** argv) {
    if(argc==7&&std::wstring_view(argv[1])==L"--crash-writer") {
        HANDLE barrier=OpenEventW(EVENT_MODIFY_STATE,FALSE,argv[3]);
        HANDLE release=OpenEventW(SYNCHRONIZE,FALSE,argv[4]);
        if(!barrier||!release) { if(barrier) CloseHandle(barrier); if(release) CloseHandle(release); return 20; }
        const std::wstring_view where=argv[5];
        const Boundary point=where==L"before"?Boundary::before_replace_boundary:where==L"reopen"?Boundary::before_reopen:Boundary::after_replace;
        auto options=optionsFor([&](Boundary at){
            if(at!=point) return false;
            if(!SetEvent(barrier)) return true;
            // Park until terminated. The parent never signals release; it ends this process with
            // TerminateProcess(91), and the kill-on-close job ends it if the parent dies first.
            // No timeout here: a timed release would let the writer finish and exit 22 before the kill.
            if(WaitForSingleObject(release,INFINITE)!=WAIT_OBJECT_0) return true;
            return false;
        });
        const bool marker=std::wstring_view(argv[6])==L"marker";
        const auto result=marker
            ?Publish(argv[2],L"enrollment-v1.json",std::vector<std::uint8_t>(markerIntended.begin(),markerIntended.end()),options)
            :Publish(argv[2],L"state-v1.json",std::vector<std::uint8_t>(newRecord.begin(),newRecord.end()),options);
        CloseHandle(release); CloseHandle(barrier);
        return result.failure?21:22;
    }
    if(argc==3&&std::wstring_view(argv[1])==L"--fresh-reader") {
        // The locked validator is the store's only read hook: it observes the committed
        // bytes under the OS lock and then aborts, so the reader never replaces the record.
        std::optional<std::vector<std::uint8_t>> observed;
        bool validatorReached=false;
        auto options=optionsFor();
        options.validateLocked=[&](const std::optional<std::vector<std::uint8_t>>& bytes) -> std::optional<Failure> {
            validatorReached=true; observed=bytes;
            return Failure{Category::state_binding,Phase::operation_binding};
        };
        const auto result=Publish(argv[2],L"state-v1.json",std::vector<std::uint8_t>(oldRecord.begin(),oldRecord.end()),options);
        if(!validatorReached||!expectedFailure(result,Category::state_binding)) return 31;
        if(!observed) return readerAbsentCode;
        const std::string_view record(reinterpret_cast<const char*>(observed->data()),observed->size());
        if(record==oldRecord) return readerOldCode;
        if(record==newRecord) return readerNewCode;
        return 30;
    }
    if(argc==3&&std::wstring_view(argv[1])==L"--fresh-marker-reader") {
        // Same locked-validator observation for enrollment-v1.json; the validator always aborts,
        // so this reader never replaces the marker.
        std::optional<std::vector<std::uint8_t>> observed;
        bool validatorReached=false;
        auto options=optionsFor();
        options.validateLocked=[&](const std::optional<std::vector<std::uint8_t>>& bytes) -> std::optional<Failure> {
            validatorReached=true; observed=bytes;
            return Failure{Category::state_binding,Phase::operation_binding};
        };
        const auto result=Publish(argv[2],L"enrollment-v1.json",std::vector<std::uint8_t>(markerIntended.begin(),markerIntended.end()),options);
        if(!validatorReached||!expectedFailure(result,Category::state_binding)) return 31;
        if(!observed) return readerAbsentCode;
        const std::string_view record(reinterpret_cast<const char*>(observed->data()),observed->size());
        if(record==markerIntended) return readerIntendedCode;
        return 30;
    }
    return 19;
}
// state: replace state-v1.json over the old record. marker: publish enrollment-v1.json with no
// marker present. record: publish state-v1.json while the enrollment marker exists and no record does.
enum class Scenario { state, marker, record };
std::wstring writerCommand(const std::filesystem::path& directory,const std::wstring& event,const wchar_t* boundary,Scenario scenario) {
    return quote(executablePath())+L" --crash-writer "+quote(directory.wstring())+L" "+quote(event)+L" "+quote(event+L"-release")+L" "+boundary+(scenario==Scenario::marker?L" marker":L" state");
}
std::wstring readerCommand(const std::filesystem::path& directory,Scenario scenario) {
    return quote(executablePath())+(scenario==Scenario::marker?L" --fresh-marker-reader ":L" --fresh-reader ")+quote(directory.wstring());
}
// Expected tokens name the accepted reader codes: old 40, new 41, absent 50, marker intended 51.
bool readerAccepts(DWORD code,std::wstring_view expected) {
    if(expected==L"old") return code==readerOldCode;
    if(expected==L"new") return code==readerNewCode;
    if(expected==L"either") return code==readerOldCode||code==readerNewCode;
    if(expected==L"absent") return code==readerAbsentCode;
    if(expected==L"intended") return code==readerIntendedCode;
    if(expected==L"absent-or-intended") return code==readerAbsentCode||code==readerIntendedCode;
    if(expected==L"absent-or-new") return code==readerAbsentCode||code==readerNewCode;
    return false;
}
bool runCrashCase(const std::filesystem::path& directory,unsigned serial,const wchar_t* boundary,const wchar_t* expected,Scenario scenario=Scenario::state) {
    DirectoryCleanup cleanup{directory};
    bool fixture=protectedDirectory(directory);
    if(scenario==Scenario::state) fixture=fixture&&writeProtectedFile(directory/L"state-v1.json",std::string(oldRecord));
    if(scenario==Scenario::record) fixture=fixture&&writeProtectedFile(directory/L"enrollment-v1.json",std::string(markerIntended));
    if(!fixture) { std::cerr<<"crash fixture setup failed; serial="<<serial<<"\n"; return false; }
    const std::wstring event=L"Local\\MotchiNativeTufStoreCrash-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(serial);
    HANDLE barrier=CreateEventW(nullptr,TRUE,FALSE,event.c_str()); if(!barrier) { std::cerr<<"barrier creation failed; win32="<<GetLastError()<<"\n"; return false; }
    HANDLE release=CreateEventW(nullptr,TRUE,FALSE,(event+L"-release").c_str());
    if(!release) { std::cerr<<"release event creation failed; win32="<<GetLastError()<<"\n"; CloseHandle(barrier); return false; }
    Process writer;
    bool ok=writer.start(writerCommand(directory,event,boundary,scenario));
    if(!ok) std::cerr<<"writer launch failed; win32="<<GetLastError()<<"\n";
    DWORD barrierWait=WAIT_FAILED;
    if(ok) { barrierWait=WaitForSingleObject(barrier,writerWaitMs); ok=barrierWait==WAIT_OBJECT_0; }
    // The kill must succeed and the writer must report exactly the injected code,
    // proving it was alive at the barrier. An already-exited writer fails here.
    DWORD writerExit=DWORD(-1);
    const bool killed=writer.terminateVerified(writerKillCode,writerExit);
    CloseHandle(release); CloseHandle(barrier);
    if(!ok||!killed) { std::cerr<<"writer barrier/kill failed; serial="<<serial<<" wait="<<barrierWait<<" killed="<<killed<<" exit="<<writerExit<<"\n"; return false; }
    Process reader;
    if(!reader.start(readerCommand(directory,scenario))) { std::cerr<<"reader launch failed; win32="<<GetLastError()<<"\n"; return false; }
    const DWORD readerWait=WaitForSingleObject(reader.process,readerTimeoutMs);
    DWORD readerExit=DWORD(-1);
    if(readerWait!=WAIT_OBJECT_0) {
        DWORD ignored=0; reader.terminateVerified(92,ignored);
        std::cerr<<"reader timed out; serial="<<serial<<"\n";
        return false;
    }
    if(!GetExitCodeProcess(reader.process,&readerExit)||!readerAccepts(readerExit,expected)) {
        std::wcerr<<L"reader assertion failed; serial="<<serial<<L" expected="<<expected<<L" exit="<<readerExit<<L"\n";
        return false;
    }
    // The marker is published first: no state record may exist at any marker kill point.
    if(scenario==Scenario::marker&&std::filesystem::exists(directory/L"state-v1.json")) {
        std::cerr<<"state record present after marker publication; serial="<<serial<<"\n"; return false;
    }
    // The record publication must leave the enrollment marker present and byte-identical.
    if(scenario==Scenario::record) {
        std::ifstream marker(directory/L"enrollment-v1.json",std::ios::binary);
        const std::string actualMarker((std::istreambuf_iterator<char>(marker)),std::istreambuf_iterator<char>());
        marker.close();
        if(actualMarker!=markerIntended) { std::cerr<<"enrollment marker missing or changed by record publication; serial="<<serial<<"\n"; return false; }
    }
    return true;
}
}

int wmain(int argc,wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
    if(argc>1) return childMain(argc,argv);
    unsigned failedAssertions=0;
    const auto now=std::chrono::steady_clock::now();
    PublishOptions options{now+std::chrono::seconds(2),[]{return false;},[]{return true;},[]{return false;},
        [](const std::optional<std::vector<std::uint8_t>>&) { return std::optional<Failure>{}; },{}};
    const auto invalid=Publish({},L"state-v1.json",{1},options);
    if(!invalid.failure || invalid.failure->category!=Category::invalid_input || invalid.failure->phase!=Phase::request_validation) {
        std::cerr<<"invalid request did not map to INVALID_INPUT / REQUEST_VALIDATION\n"; return 1;
    }
    {
        const auto pre=newDirectory(9001), post=newDirectory(9002), moved=newDirectory(9003);
        if(!runCrashCase(pre,9001,L"before",L"old")) {
            std::cerr<<"FAIL: killed at pre-replacement barrier did not reload the exact old record through the locked validator\n"; return 1;
        }
        std::cout<<"PASS: pre-replacement kill reloaded the exact old record\n";
        if(!runCrashCase(post,9002,L"after",L"either")) {
            std::cerr<<"FAIL: post-replacement kill did not reload one exact complete old or new record\n"; return 1;
        }
        std::cout<<"PASS: post-replacement kill reloaded one exact complete old or new record\n";
        // Mutation control: with the barrier after rename the reader must load the exact NEW
        // record (code 41), which is the case-1 old-record assertion failing.
        if(!runCrashCase(moved,9003,L"after",L"new")) {
            std::cerr<<"FAIL: regression control did not load the exact new record with the barrier after rename\n"; return 1;
        }
        std::cout<<"PASS: regression control reproduced case-1 failure after rename (exact new record)\n";
        const auto restored=newDirectory(9004);
        if(!runCrashCase(restored,9004,L"before",L"old")) {
            std::cerr<<"FAIL: restored pre-replacement barrier no longer reloads the exact old record\n"; return 1;
        }
        std::cout<<"PASS: restored pre-replacement barrier preserves case 1\n";
        std::filesystem::remove_all(pre); std::filesystem::remove_all(post); std::filesystem::remove_all(moved); std::filesystem::remove_all(restored);
    }
    {
        // DS-08 enrollment kill points: at boundary entry (before the final checks and the replacement)
        // and after a successful replacement. NOT covered: a kill after a replacement that reported failure,
        // and the ordinary full load and startup validation, for which the store has no API.
        if(!runCrashCase(newDirectory(9005),9005,L"before",L"absent",Scenario::marker)) { std::cerr<<"FAIL: enrollment marker killed before replacement invocation left a marker\n"; return 1; }
        std::cout<<"PASS: enrollment marker killed before replacement left no marker\n";
        if(!runCrashCase(newDirectory(9006),9006,L"after",L"absent-or-intended",Scenario::marker)) { std::cerr<<"FAIL: enrollment marker killed after replacement was neither absent nor exact intended bytes\n"; return 1; }
        std::cout<<"PASS: enrollment marker killed after replacement was absent or exact intended\n";
        if(!runCrashCase(newDirectory(9007),9007,L"reopen",L"absent-or-intended",Scenario::marker)) { std::cerr<<"FAIL: enrollment marker killed before reopen was neither absent nor exact intended bytes\n"; return 1; }
        std::cout<<"PASS: enrollment marker killed before reopen was absent or exact intended\n";
        // Record publication (state-v1.json) with the marker present and no record yet.
        if(!runCrashCase(newDirectory(9008),9008,L"before",L"absent",Scenario::record)) { std::cerr<<"FAIL: record killed before replacement invocation was not absent with marker intact\n"; return 1; }
        std::cout<<"PASS: record killed before replacement left no record with marker intact\n";
        if(!runCrashCase(newDirectory(9009),9009,L"after",L"absent-or-new",Scenario::record)) { std::cerr<<"FAIL: record killed after replacement was neither absent nor exact intended bytes\n"; return 1; }
        std::cout<<"PASS: record killed after replacement was absent or exact intended, marker intact\n";
        if(!runCrashCase(newDirectory(9010),9010,L"reopen",L"absent-or-new",Scenario::record)) { std::cerr<<"FAIL: record killed before reopen was neither absent nor exact intended bytes\n"; return 1; }
        std::cout<<"PASS: record killed before reopen was absent or exact intended, marker intact\n";
    }
    const auto badName=Publish(std::filesystem::path(L"."),L"other.json",{1},options);
    if(!badName.failure || badName.failure->category!=Category::invalid_input) {
        std::cerr<<"unapproved name was accepted\n"; return 1;
    }
    const auto oversized=Publish(std::filesystem::path(L"."),L"enrollment-v1.json",std::vector<std::uint8_t>(513),options);
    if(!oversized.failure || oversized.failure->category!=Category::invalid_input) {
        std::cerr<<"oversized marker was accepted\n"; return 1;
    }

    unsigned id=0;
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.lock","")) { std::cerr<<"BLOCKED: protected contention lock setup\n"; return 2; }
        bool lockDeleteBlocked=false, directoryRenameBlocked=false;
        BOOL lockDeleted=FALSE, directoryRenamed=FALSE;
        bool hookReached=false;
        const auto moved=directory.wstring()+L"-moved";
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},optionsFor([&](Boundary at){
            if(at!=Boundary::after_lock) return false;
            hookReached=true;
            lockDeleted=DeleteFileW((directory/L"state-v1.lock").c_str());
            lockDeleteBlocked=lockDeleted==FALSE && GetFileAttributesW((directory/L"state-v1.lock").c_str())!=INVALID_FILE_ATTRIBUTES;
            directoryRenamed=MoveFileExW(directory.c_str(),moved.c_str(),MOVEFILE_WRITE_THROUGH);
            directoryRenameBlocked=directoryRenamed==FALSE && GetFileAttributesW(directory.c_str())!=INVALID_FILE_ATTRIBUTES;
            return true;
        }));
        if(!expectedFailure(result,Category::state_io)||!lockDeleteBlocked||!directoryRenameBlocked) {
            std::cerr<<"directory/lock pinning failed: lock-delete-blocked="<<lockDeleteBlocked
                     <<" directory-rename-blocked="<<directoryRenameBlocked<<" lock-delete="<<lockDeleted
                     <<" lock-attrs="<<GetFileAttributesW((directory/L"state-v1.lock").c_str())
                     <<" directory-rename="<<directoryRenamed<<" hook="<<hookReached
                     <<" phase="<<(result.failure?static_cast<int>(result.failure->phase):-1)
                     <<" win32="<<(result.failure?result.failure->nativeError:0)<<"\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.lock","")) { std::cerr<<"BLOCKED: share-delete positive-control setup\n"; return 2; }
        HANDLE first=CreateFileW((directory/L"state-v1.lock").c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
        if(first==INVALID_HANDLE_VALUE) { std::cerr<<"BLOCKED: legacy lock open control\n"; return 2; }
        OVERLAPPED firstOv{};
        if(!LockFileEx(first,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&firstOv)) {
            CloseHandle(first); std::cerr<<"BLOCKED: legacy lock acquire control\n"; return 2;
        }
        const auto movedLock=directory/L"renamed-while-locked";
        const bool moved=MoveFileExW((directory/L"state-v1.lock").c_str(),movedLock.c_str(),MOVEFILE_WRITE_THROUGH)!=FALSE;
        HANDLE second=INVALID_HANDLE_VALUE;
        OVERLAPPED secondOv{};
        bool secondLock=false;
        if(moved&&writeProtectedFile(directory/L"state-v1.lock","")) {
            second=CreateFileW((directory/L"state-v1.lock").c_str(),GENERIC_READ|GENERIC_WRITE,
                FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
            if(second!=INVALID_HANDLE_VALUE) secondLock=LockFileEx(second,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&secondOv)!=FALSE;
        }
        if(secondLock) UnlockFileEx(second,0,1,0,&secondOv);
        if(second!=INVALID_HANDLE_VALUE) CloseHandle(second);
        UnlockFileEx(first,0,1,0,&firstOv); CloseHandle(first);
        const auto dir2=newDirectory(++id), movedDir=std::filesystem::path(dir2.wstring()+L"-renamed");
        if(!protectedDirectory(dir2)) { std::cerr<<"BLOCKED: directory rename positive-control setup\n"; return 2; }
        HANDLE directoryHandle=CreateFileW(dir2.c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES|DELETE,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
        const bool directoryMoved=directoryHandle!=INVALID_HANDLE_VALUE &&
            MoveFileExW(dir2.c_str(),movedDir.c_str(),MOVEFILE_WRITE_THROUGH)!=FALSE;
        if(directoryHandle!=INVALID_HANDLE_VALUE) CloseHandle(directoryHandle);
        if(!moved||!secondLock||!directoryMoved) {
            std::cerr<<"BLOCKED: share-delete positive control incomplete; lock-moved="<<moved
                     <<" second-lock-acquired="<<secondLock<<" directory-moved="<<directoryMoved<<"\n";
        } else std::cout<<"PASS: share-delete allows lock replacement and pinned-directory rename\n";
        std::filesystem::remove_all(directory);
        std::filesystem::remove_all(movedDir);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.lock","")) { std::cerr<<"BLOCKED: protected contention lock setup\n"; return 2; }
        HANDLE lock=CreateFileW((directory/L"state-v1.lock").c_str(),GENERIC_READ|GENERIC_WRITE,
            FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
        if(lock==INVALID_HANDLE_VALUE) { std::cerr<<"BLOCKED: could not open DELETE-sharing contention lock\n"; return 2; }
        OVERLAPPED ov{};
        if(!LockFileEx(lock,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&ov)) {
            CloseHandle(lock); std::cerr<<"BLOCKED: could not hold DELETE-sharing contention lock\n"; return 2;
        }
        const auto started=std::chrono::steady_clock::now();
        const auto timed=Publish(directory,L"state-v1.json",{'{','}'},optionsFor());
        const auto elapsed=std::chrono::steady_clock::now()-started;
        UnlockFileEx(lock,0,1,0,&ov); CloseHandle(lock);
        if(!expectedFailure(timed,Category::state_timeout)||elapsed<std::chrono::milliseconds(1800)||elapsed>std::chrono::seconds(3)) {
            std::cerr<<"DELETE-sharing lock contention did not wait to STATE_TIMEOUT; elapsed-ms="
                     <<std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()<<"\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.lock","")) { std::cerr<<"BLOCKED: protected contention lock setup\n"; return 2; }
        HANDLE lock=CreateFileW((directory/L"state-v1.lock").c_str(),GENERIC_READ|GENERIC_WRITE,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_ALWAYS,FILE_FLAG_OVERLAPPED,nullptr);
        if(lock==INVALID_HANDLE_VALUE) { std::cerr<<"BLOCKED: could not open contention lock\n"; return 2; }
        OVERLAPPED ov{};
        if(!LockFileEx(lock,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&ov)) {
            CloseHandle(lock); std::cerr<<"BLOCKED: could not hold contention lock\n"; return 2;
        }
        const auto started=std::chrono::steady_clock::now();
        const auto timed=Publish(directory,L"state-v1.json",{'{','}'},optionsFor());
        const auto elapsed=std::chrono::steady_clock::now()-started;
        UnlockFileEx(lock,0,1,0,&ov); CloseHandle(lock);
        if(!expectedFailure(timed,Category::state_timeout)||elapsed<std::chrono::milliseconds(1800)||elapsed>std::chrono::seconds(3)) {
            std::cerr<<"two-second lock deadline failed; elapsed-ms="
                     <<std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()<<"\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        // A second adapter writer must reach the lock and time out there, not
        // fail earlier on a sharing conflict with the first writer's handles.
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected two-writer fixture setup\n"; return 2; }
        std::optional<Failure> second;
        const auto first=Publish(directory,L"state-v1.json",{'{','}'},optionsFor([&](Boundary at){
            if(at!=Boundary::after_lock) return false;
            auto brief=optionsFor(); brief.deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(200);
            second=Publish(directory,L"state-v1.json",{'{','}'},brief).failure;
            return true;
        }));
        if(!second||second->category!=Category::state_timeout||second->phase!=Phase::locked_read) {
            std::cerr<<"second adapter writer did not wait on the lock; category="<<(second?static_cast<int>(second->category):-1)
                     <<" phase="<<(second?static_cast<int>(second->phase):-1)<<" native="<<(second?second->nativeError:0)<<"\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        // Pause writer A as soon as the lock name is visible. Writer B must
        // observe its atomically protected ACL and reach LockFileEx rather
        // than rejecting a transient object as corrupt.
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: atomic lock ACL fixture setup\n"; return 2; }
        std::optional<Failure> second;
        const auto first=Publish(directory,L"state-v1.json",{'a'},optionsFor([&](Boundary at){
            if(at!=Boundary::after_lock_create) return false;
            auto brief=optionsFor(); brief.deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(200);
            second=Publish(directory,L"state-v1.json",{'b'},brief).failure;
            return false;
        }));
        if(!second||second->category==Category::state_corrupt||
           (second->category!=Category::state_timeout&&second->category!=Category::state_durability_uncertain)) {
            std::cerr<<"second writer rejected newly visible lock before OS locking; category="
                     <<(second?static_cast<int>(second->category):-1)<<"\n"; ++failedAssertions;
        }
        (void)first;
        std::filesystem::remove_all(directory);
    }
    {
        // After the final expiry evaluation no caller code may run before the
        // rename: time spent in it could carry the metadata past its expiry.
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected late-expiry fixture setup\n"; return 2; }
        bool atBoundary=false, expiryEvaluated=false, replaced=false, calledAfterExpiry=false;
        auto late=optionsFor([&](Boundary at){
            if(at==Boundary::before_replace_boundary) atBoundary=true;
            if(at==Boundary::after_replace) replaced=true;
            return false;
        });
        late.cancelled=[&] { if(expiryEvaluated&&!replaced) calledAfterExpiry=true; return false; };
        late.expired=[&] { if(atBoundary&&!replaced) expiryEvaluated=true; return false; };
        (void)Publish(directory,L"state-v1.json",{'{','}'},late);
        if(!expiryEvaluated||!replaced||calledAfterExpiry) {
            std::cerr<<"caller code ran between the final expiry evaluation and the rename\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"enrollment-v1.json","marker")) { std::cerr<<"BLOCKED: marker duplicate fixture setup\n"; return 2; }
        bool validatedMarker=false;
        auto duplicateOptions=optionsFor();
        duplicateOptions.validateLocked=[&](const std::optional<std::vector<std::uint8_t>>& current) {
            validatedMarker=current&&std::string(current->begin(),current->end())=="marker";
            return std::optional<Failure>{};
        };
        const auto duplicate=Publish(directory,L"enrollment-v1.json",{'n','e','w'},duplicateOptions);
        std::ifstream input(directory/L"enrollment-v1.json",std::ios::binary);
        const std::string actual((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        if(!validatedMarker||!expectedFailure(duplicate,Category::state_exists)||actual!="marker") {
            std::cerr<<"existing enrollment marker was replaced or not reported STATE_EXISTS\n"; return 1;
        }
        input.close();
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.json","record-B")) { std::cerr<<"BLOCKED: stale caller snapshot fixture setup\n"; return 2; }
        bool validated=false;
        auto stale=optionsFor();
        stale.validateLocked=[&](const std::optional<std::vector<std::uint8_t>>& current) -> std::optional<Failure> {
            validated=current && std::string(current->begin(),current->end())=="record-B";
            return Failure{Category::state_binding,Phase::operation_binding};
        };
        const auto result=Publish(directory,L"state-v1.json",{'r','e','c','o','r','d','-','A'},stale);
        std::ifstream input(directory/L"state-v1.json",std::ios::binary);
        const std::string actual((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        if(!validated||!expectedFailure(result,Category::state_binding)||actual!="record-B") {
            std::cerr<<"stale caller transition replaced bytes without locked policy validation\n"; return 1;
        }
        input.close();
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.json","validated")) { std::cerr<<"BLOCKED: snapshot write-sharing fixture setup\n"; return 2; }
        bool validated=false, externalWriteOpened=false;
        auto protectedSnapshot=optionsFor([&](Boundary at){
            if(at!=Boundary::before_replace_boundary) return false;
            HANDLE writer=CreateFileW((directory/L"state-v1.json").c_str(),GENERIC_WRITE,
                FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
            externalWriteOpened=writer!=INVALID_HANDLE_VALUE;
            if(externalWriteOpened) CloseHandle(writer);
            return false;
        });
        protectedSnapshot.validateLocked=[&](const std::optional<std::vector<std::uint8_t>>& current) {
            validated=current&&std::string(current->begin(),current->end())=="validated";
            return std::optional<Failure>{};
        };
        const auto result=Publish(directory,L"state-v1.json",{'n','e','w'},protectedSnapshot);
        if(!validated||externalWriteOpened||!expectedFailure(result,Category::state_durability_uncertain)) {
            std::cerr<<"validated snapshot permitted a concurrent write; opened="<<externalWriteOpened<<"\n"; ++failedAssertions;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: absent destination collision fixture setup\n"; return 2; }
        bool raced=false;
        const auto result=Publish(directory,L"state-v1.json",{'n','e','w'},optionsFor([&](Boundary at){
            if(at==Boundary::before_replace_boundary) raced=writeProtectedFile(directory/L"state-v1.json","arrived-after-check");
            return false;
        }));
        std::ifstream input(directory/L"state-v1.json",std::ios::binary);
        const std::string actual((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        input.close();
        if(!raced||!expectedFailure(result,Category::state_durability_uncertain)||actual!="arrived-after-check") {
            std::cerr<<"absent destination race overwrote unvalidated bytes; raced="<<raced<<" actual="<<actual<<"\n"; ++failedAssertions;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected deadline fixture setup\n"; return 2; }
        bool deadlineHookReached=false;
        auto late=optionsFor([&](Boundary at){if(at==Boundary::before_replace_boundary){deadlineHookReached=true;Sleep(2200);} return false;});
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},late);
        if(!expectedFailure(result,Category::state_timeout)||std::filesystem::exists(directory/L"state-v1.json")) {
            std::cerr<<"publication deadline assertion failed; category="<<(result.failure?static_cast<int>(result.failure->category):-1)
                     <<" phase="<<(result.failure?static_cast<int>(result.failure->phase):-1)
                     <<" native="<<(result.failure?result.failure->nativeError:0)
                     <<" hook="<<deadlineHookReached
                     <<" committed="<<std::filesystem::exists(directory/L"state-v1.json")<<"\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected cancellation fixture setup\n"; return 2; }
        auto cancelled=optionsFor(); cancelled.cancelled=[] { return true; };
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},cancelled);
        if(!expectedFailure(result,Category::state_timeout)||std::filesystem::exists(directory/L"state-v1.json")) {
            std::cerr<<"uncontended lock acquisition bypassed cancellation\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.lock","")) { std::cerr<<"BLOCKED: protected cancellation lock setup\n"; return 2; }
        HANDLE lock=CreateFileW((directory/L"state-v1.lock").c_str(),GENERIC_READ|GENERIC_WRITE,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_ALWAYS,FILE_FLAG_OVERLAPPED,nullptr);
        if(lock==INVALID_HANDLE_VALUE) { std::cerr<<"BLOCKED: could not open cancellation lock\n"; return 2; }
        OVERLAPPED ov{};
        if(!LockFileEx(lock,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&ov)) {
            CloseHandle(lock); std::cerr<<"BLOCKED: could not hold cancellation lock\n"; return 2;
        }
        auto cancelled=optionsFor(); cancelled.cancelled=[] { return true; };
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},cancelled);
        UnlockFileEx(lock,0,1,0,&ov); CloseHandle(lock);
        if(!expectedFailure(result,Category::state_timeout)) { std::cerr<<"lock cancellation did not fail as STATE_TIMEOUT\n"; return 1; }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.json","{}")) { std::cerr<<"BLOCKED: ACL fixture setup\n"; return 2; }
        if(SetNamedSecurityInfoW(const_cast<LPWSTR>((directory/L"state-v1.json").c_str()),SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS) {
            std::cerr<<"BLOCKED: host refused ACL mutation fixture\n";
        } else {
            const auto result=Publish(directory,L"state-v1.json",{'{','}'},optionsFor());
            if(!expectedFailure(result,Category::state_corrupt)) { std::cerr<<"ACL-invalid committed file was accepted\n"; return 1; }
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.json","{}")) { std::cerr<<"BLOCKED: owner fixture setup\n"; return 2; }
        std::array<std::uint8_t,SECURITY_MAX_SID_SIZE> administrators{};
        DWORD administratorsSize=static_cast<DWORD>(administrators.size());
        if(!CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,administrators.data(),&administratorsSize)) {
            std::cerr<<"BLOCKED: could not form alternate owner SID\n";
        } else if(SetNamedSecurityInfoW(const_cast<LPWSTR>((directory/L"state-v1.json").c_str()),SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION,reinterpret_cast<PSID>(administrators.data()),nullptr,nullptr,nullptr)!=ERROR_SUCCESS) {
            std::cerr<<"BLOCKED: host refused alternate owner fixture; win32-error="<<GetLastError()<<"\n";
        } else {
            const auto result=Publish(directory,L"state-v1.json",{'{','}'},optionsFor());
            if(!expectedFailure(result,Category::state_corrupt)) { std::cerr<<"different-owner state file was accepted\n"; return 1; }
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.json","{}")) { std::cerr<<"BLOCKED: hard-link fixture setup\n"; return 2; }
        if(!CreateHardLinkW((directory/L"hardlink.json").c_str(),(directory/L"state-v1.json").c_str(),nullptr)) {
            std::cerr<<"BLOCKED: filesystem refused hard-link fixture\n";
        } else {
            const auto linked=Publish(directory,L"state-v1.json",{'{','}'},optionsFor());
            if(!expectedFailure(linked,Category::state_corrupt)) { std::cerr<<"hard-linked committed file was accepted\n"; return 1; }
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto target=newDirectory(++id), parent=target.parent_path(), alias=parent/(target.filename().wstring()+L"-junction");
        if(!protectedDirectory(target)) { std::cerr<<"BLOCKED: ancestor reparse fixture target setup\n"; return 2; }
        if(!CreateSymbolicLinkW(alias.c_str(),target.c_str(),SYMBOLIC_LINK_FLAG_DIRECTORY|SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
            std::cerr<<"BLOCKED: host refused ancestor directory reparse fixture; win32-error="<<GetLastError()<<"\n";
        } else {
            const auto result=Publish(alias,L"state-v1.json",{'{','}'},optionsFor());
            if(!expectedFailure(result,Category::state_corrupt)) { std::cerr<<"ancestor directory reparse point was accepted\n"; return 1; }
        }
        std::filesystem::remove_all(alias);
        std::filesystem::remove_all(target);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"link-target","x")) { std::cerr<<"BLOCKED: reparse fixture setup\n"; return 2; }
        if(!CreateSymbolicLinkW((directory/L"state-v1.json").c_str(),(directory/L"link-target").c_str(),SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
            std::cerr<<"BLOCKED: host policy does not permit symlink fixture; win32-error="<<GetLastError()<<"\n";
        } else {
            const auto linked=Publish(directory,L"state-v1.json",{'{','}'},optionsFor());
            if(!expectedFailure(linked,Category::state_corrupt)) { std::cerr<<"reparse-point committed file was accepted\n"; return 1; }
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.json","{}")) { std::cerr<<"BLOCKED: identity-swap fixture setup\n"; return 2; }
        bool swapped=false;
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},optionsFor([&](Boundary at){
            if(at!=Boundary::before_replace_checks) return false;
            swapped=DeleteFileW((directory/L"state-v1.json").c_str())!=FALSE && writeProtectedFile(directory/L"state-v1.json","{} ");
            return false;
        }));
        if(!swapped||!expectedFailure(result,Category::state_corrupt)) { std::cerr<<"committed-name identity swap was not rejected\n"; return 1; }
        std::filesystem::remove_all(directory);
    }

    struct FaultCase final { Boundary boundary; Category category; };
    const std::array<FaultCase,10> faults{{
        {Boundary::after_lock,Category::state_io},
        {Boundary::after_temp_create,Category::state_io},
        {Boundary::after_temp_write,Category::state_io},
        {Boundary::after_temp_flush,Category::state_io},
        {Boundary::before_replace_checks,Category::state_io},
        {Boundary::before_replace_boundary,Category::state_timeout},
        {Boundary::after_replace,Category::state_durability_uncertain},
        {Boundary::after_durability,Category::state_durability_uncertain},
        {Boundary::before_reopen,Category::state_durability_uncertain},
        {Boundary::after_reopen,Category::state_durability_uncertain}
    }};
    for(const auto& item:faults) {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected disposable directory ACL setup\n"; return 2; }
        const std::vector<std::uint8_t> bytes{'{','}'};
        bool reached=false;
        const auto result=Publish(directory,L"state-v1.json",bytes,optionsFor([&](Boundary at){if(at==item.boundary) reached=true;return at==item.boundary;}));
        if(!reached) { std::cerr<<"FAIL: contract-reachable publication boundary "<<static_cast<int>(item.boundary)<<" was not reached\n"; ++failedAssertions; std::filesystem::remove_all(directory); continue; }
        if(!expectedFailure(result,item.category)) { std::cerr<<"publication fault mapped to wrong result at boundary "<<id<<" expected="<<static_cast<int>(item.category)<<" actual="<<(result.failure?static_cast<int>(result.failure->category):-1)<<" phase="<<(result.failure?static_cast<int>(result.failure->phase):-1)<<"\n"; return 1; }
        const Phase expectedPhase=item.boundary==Boundary::after_lock?Phase::locked_read:Phase::publication;
        if(result.failure->phase!=expectedPhase) { std::cerr<<"publication fault mapped to wrong phase at boundary "<<id<<"\n"; return 1; }
        const bool postBoundary=item.boundary==Boundary::after_replace||item.boundary==Boundary::after_durability||item.boundary==Boundary::before_reopen||item.boundary==Boundary::after_reopen;
        if(!postBoundary&&std::filesystem::exists(directory/L"state-v1.json")) { std::cerr<<"pre-boundary fault changed committed bytes at boundary "<<id<<"\n"; return 1; }
        if(!postBoundary) {
            for(const auto& entry:std::filesystem::directory_iterator(directory)) {
                if(entry.path().filename().wstring().rfind(L".state-v1-tmp-",0)==0) {
                    std::cerr<<"pre-boundary fault left an orphan temporary file at boundary "<<id<<"\n"; return 1;
                }
            }
        }
        if((item.boundary==Boundary::after_replace||item.boundary==Boundary::after_durability)&&result.failure->diagnosticReopen!=DiagnosticReopen::opened) {
            std::cerr<<"post-boundary durability fault skipped diagnostic reopen at boundary "<<id<<"\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: late expiry fixture setup\n"; return 2; }
        unsigned evaluations=0;
        auto late=optionsFor();
        late.expired=[&] { return ++evaluations==4; };
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},late);
        if(!expectedFailure(result,Category::state_durability_uncertain)) {
            std::cerr<<"late expiry overrode uncertain namespace durability\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: late clock fixture setup\n"; return 2; }
        unsigned evaluations=0;
        auto late=optionsFor();
        late.clockTrusted=[&] { return ++evaluations!=4; };
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},late);
        if(!expectedFailure(result,Category::state_durability_uncertain)) {
            std::cerr<<"late clock failure overrode uncertain namespace durability\n"; return 1;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected disposable directory ACL setup\n"; return 2; }
        const std::vector<std::uint8_t> bytes{'{','}'};
        const auto result=Publish(directory,L"state-v1.json",bytes,optionsFor());
        if(!expectedFailure(result,Category::state_durability_uncertain)) { std::cerr<<"unqualified namespace durability was reported as success\n"; return 1; }
        if(result.failure->nativeError!=0) { std::cerr<<"replacement failed; native-status="<<result.failure->nativeError<<"\n"; return 1; }
        std::ifstream input(directory/L"state-v1.json",std::ios::binary);
        const std::string actual((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        if(actual!="{}") {
            std::cerr<<"exact reopen bytes were not published; win32-error="<<result.failure->nativeError
                     <<" diagnostic-reopen="<<static_cast<int>(result.failure->diagnosticReopen)<<"\n";
            ++failedAssertions;
        }
        input.close();  // An open stream would block removal of the case directory.
        std::filesystem::remove_all(directory);
    }
    {
        // An existing committed record is replaced while the adapter holds it open.
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.json","old-record")) { std::cerr<<"BLOCKED: replacement fixture setup\n"; return 2; }
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},optionsFor());
        std::ifstream input(directory/L"state-v1.json",std::ios::binary);
        const std::string actual((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        input.close();
        std::size_t entries=0;
        for(const auto& entry:std::filesystem::directory_iterator(directory)) { (void)entry; ++entries; }
        if(!expectedFailure(result,Category::state_durability_uncertain)||result.failure->nativeError!=0||actual!="{}"||entries!=2) {
            std::cerr<<"existing record was not replaced; native-status="<<(result.failure?result.failure->nativeError:0)<<" entries="<<entries<<"\n"; ++failedAssertions;
        }
        std::filesystem::remove_all(directory);
    }
    {
        // A refused replacement keeps the old record, stays uncertain and performs the diagnostic reopen.
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)||!writeProtectedFile(directory/L"state-v1.json","old-record")) { std::cerr<<"BLOCKED: refused replacement fixture setup\n"; return 2; }
        HANDLE blocker=INVALID_HANDLE_VALUE;
        const auto result=Publish(directory,L"state-v1.json",{'{','}'},optionsFor([&](Boundary at){
            if(at==Boundary::before_replace_boundary)
                blocker=CreateFileW((directory/L"state-v1.json").c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
            return false;
        }));
        const bool held=blocker!=INVALID_HANDLE_VALUE;
        if(held) CloseHandle(blocker);
        std::ifstream input(directory/L"state-v1.json",std::ios::binary);
        const std::string actual((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        input.close();
        if(!held||!expectedFailure(result,Category::state_durability_uncertain)||result.failure->nativeError==0||
           result.failure->diagnosticReopen!=DiagnosticReopen::opened||actual!="old-record") {
            std::cerr<<"refused replacement was not reported; held="<<held<<"\n"; ++failedAssertions;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: boundary expiry fixture setup\n"; return 2; }
        unsigned evaluations=0; bool boundaryReached=false;
        auto late=optionsFor([&](Boundary at){boundaryReached=boundaryReached||at==Boundary::before_replace_boundary; return false;});
        late.expired=[&] { return ++evaluations==3; };
        const auto result=Publish(directory,L"state-v1.json",{'x'},late);
        if(!boundaryReached||!expectedFailure(result,Category::expired)||std::filesystem::exists(directory/L"state-v1.json")) {
            std::cerr<<"expiry arising at replacement boundary did not prevent rename; evaluations="<<evaluations
                     <<" category="<<(result.failure?static_cast<int>(result.failure->category):-1)<<"\n"; ++failedAssertions;
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: boundary clock fixture setup\n"; return 2; }
        unsigned evaluations=0; bool boundaryReached=false;
        auto late=optionsFor([&](Boundary at){boundaryReached=boundaryReached||at==Boundary::before_replace_boundary; return false;});
        late.clockTrusted=[&] { return ++evaluations!=3; };
        const auto result=Publish(directory,L"state-v1.json",{'x'},late);
        if(!boundaryReached||!expectedFailure(result,Category::clock_untrusted)||std::filesystem::exists(directory/L"state-v1.json")) {
            std::cerr<<"clock distrust arising at replacement boundary did not prevent rename; evaluations="<<evaluations
                     <<" category="<<(result.failure?static_cast<int>(result.failure->category):-1)<<"\n"; ++failedAssertions;
        }
        std::filesystem::remove_all(directory);
    }
    if(failedAssertions!=0) { std::cerr<<"FAIL: "<<failedAssertions<<" required store assertions failed\n"; return 1; }
    std::cout<<"native store reachable fault corpus PASS\n";
    return 0;
}
