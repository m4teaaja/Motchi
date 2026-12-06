#include "../store/store.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <objbase.h>
#include <winioctl.h>
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>

using namespace motchi::native_tuf::store;
namespace {
const std::filesystem::path fixtures=MOTCHI_TRANSACTION_FIXTURES;
std::vector<std::uint8_t> read(const std::filesystem::path& p) { std::ifstream f(p,std::ios::binary); return {std::istreambuf_iterator<char>(f),{}}; }
bool protectedDirectoryAcl(const std::filesystem::path& path);
bool protectedDirectory(const std::filesystem::path& path) {
    std::filesystem::create_directories(path); HANDLE token{};
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
    DWORD size{}; GetTokenInformation(token,TokenUser,nullptr,0,&size); std::vector<std::uint8_t> userBytes(size);
    const bool got=size&&GetTokenInformation(token,TokenUser,userBytes.data(),size,&size); CloseHandle(token); if(!got) return false;
    std::array<std::uint8_t,SECURITY_MAX_SID_SIZE> systemBytes{}; DWORD systemSize=static_cast<DWORD>(systemBytes.size());
    if(!CreateWellKnownSid(WinLocalSystemSid,nullptr,systemBytes.data(),&systemSize)) return false;
    EXPLICIT_ACCESSW entries[2]{}; for(auto& e:entries) { e.grfAccessPermissions=FILE_ALL_ACCESS;e.grfAccessMode=SET_ACCESS;e.grfInheritance=NO_INHERITANCE;e.Trustee.TrusteeForm=TRUSTEE_IS_SID;e.Trustee.TrusteeType=TRUSTEE_IS_USER; }
    entries[0].Trustee.ptstrName=static_cast<LPWSTR>(reinterpret_cast<TOKEN_USER*>(userBytes.data())->User.Sid);
    entries[1].Trustee.ptstrName=reinterpret_cast<LPWSTR>(systemBytes.data()); PACL acl{};
    if(SetEntriesInAclW(2,entries,nullptr,&acl)!=ERROR_SUCCESS) return false;
    const auto rc=SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,nullptr,nullptr,acl,nullptr); LocalFree(acl); return rc==ERROR_SUCCESS;
}
bool protectedFile(const std::filesystem::path& p,const std::vector<std::uint8_t>& b) {
    { std::ofstream f(p,std::ios::binary); if(!f.write(reinterpret_cast<const char*>(b.data()),static_cast<std::streamsize>(b.size()))) return false; }
    return protectedDirectoryAcl(p);
}
bool protectedDirectoryAcl(const std::filesystem::path& path) {
    HANDLE token{}; if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false; DWORD size{}; GetTokenInformation(token,TokenUser,nullptr,0,&size); std::vector<std::uint8_t> ub(size); bool got=size&&GetTokenInformation(token,TokenUser,ub.data(),size,&size); CloseHandle(token); if(!got)return false;
    std::array<std::uint8_t,SECURITY_MAX_SID_SIZE> sb{}; DWORD ss=static_cast<DWORD>(sb.size()); if(!CreateWellKnownSid(WinLocalSystemSid,nullptr,sb.data(),&ss))return false;
    EXPLICIT_ACCESSW es[2]{}; for(auto& e:es){e.grfAccessPermissions=FILE_ALL_ACCESS;e.grfAccessMode=SET_ACCESS;e.grfInheritance=NO_INHERITANCE;e.Trustee.TrusteeForm=TRUSTEE_IS_SID;e.Trustee.TrusteeType=TRUSTEE_IS_USER;}
    es[0].Trustee.ptstrName=static_cast<LPWSTR>(reinterpret_cast<TOKEN_USER*>(ub.data())->User.Sid); es[1].Trustee.ptstrName=reinterpret_cast<LPWSTR>(sb.data()); PACL a{}; if(SetEntriesInAclW(2,es,nullptr,&a)!=ERROR_SUCCESS)return false;
    const auto rc=SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,nullptr,nullptr,a,nullptr); LocalFree(a); return rc==ERROR_SUCCESS;
}
LoadOptions options() {
    LoadOptions out{}; out.deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    out.cancelled=[]{return false;}; out.trustedNowUnixNano=[]{return std::optional<std::int64_t>{1797000000000000000LL};};
    out.clock={1790000000000000000LL,1800000000000000000LL,1000000000LL}; out.requestedEnvironment="test";
    out.authenticatedRootChain={{1,std::string(64,'a'),2829}}; return out;
}
bool failure(const Result<Loaded>& r,Category c,Phase p) { return !r.value&&r.failure&&r.failure->category==c&&r.failure->phase==p; }
std::filesystem::path caseDir(const std::filesystem::path& root,unsigned id) { return root/(L"case-"+std::to_wstring(id)); }
bool writePair(const std::filesystem::path& d,const std::vector<std::uint8_t>& m,const std::vector<std::uint8_t>& r) {
    return protectedDirectory(d)&&protectedFile(d/L"enrollment-v1.json",m)&&protectedFile(d/L"state-v1.json",r);
}
std::map<std::wstring,std::vector<std::uint8_t>> snapshot(const std::filesystem::path& d) {
    std::map<std::wstring,std::vector<std::uint8_t>> out;
    for(const auto& e:std::filesystem::directory_iterator(d)) if(e.is_regular_file()) out.emplace(e.path().filename().wstring(),read(e.path()));
    return out;
}
std::map<std::wstring,std::vector<std::uint8_t>> committed(const std::filesystem::path& d) {
    std::map<std::wstring,std::vector<std::uint8_t>> out;
    for(const auto* name:{L"enrollment-v1.json",L"state-v1.json"}) if(std::filesystem::exists(d/name)) out.emplace(name,read(d/name));
    return out;
}
bool unchangedFailure(const std::filesystem::path& d,const LoadOptions& o,Category c,Phase p) {
    const auto before=committed(d); const auto result=Load(d,o);
    return failure(result,c,p)&&committed(d)==before;
}
}
// DS-08 restart. A writer child is killed at a publication point, or after a refused replacement,
// then a fresh child runs the ordinary read-only Load. Accepted outcomes: the exact old record, the
// exact new record, or one typed failure with no data. Mixed or partial bytes are never accepted.
namespace {
constexpr DWORD kRestartKillCode=91;
constexpr DWORD kRestartReadTimeoutMs=10000;
constexpr DWORD kRestartOldCode=60;
constexpr DWORD kRestartNewCode=61;
// When true, the writer holds the destination without FILE_SHARE_DELETE at the replacement
// boundary, so the rename is refused. Setting it to false is the counter-proof that case 10 is not vacuous.
constexpr bool kHoldDestinationForRefusal=true;
constexpr DWORD restartFailureCode(Category c,Phase p) { return 200+static_cast<DWORD>(c)*16+static_cast<DWORD>(p); }
std::vector<std::uint8_t> markerFixture() { return read(fixtures/L"enrollment"/L"valid"/L"marker.json"); }
std::vector<std::uint8_t> oldFixture() { return read(fixtures/L"valid"/L"minimal.json"); }
std::vector<std::uint8_t> freshFixture() { return read(fixtures/L"valid"/L"populated.json"); }
motchi::native_tuf::codec::Json jsonOf(const std::vector<std::uint8_t>& bytes) { return motchi::native_tuf::codec::Json::parse(std::string(bytes.begin(),bytes.end())); }
PublishOptions restartPublishOptions(std::function<bool(Boundary)> inject) {
    return {std::chrono::steady_clock::now()+std::chrono::seconds(2),[]{return false;},[]{return true;},[]{return false;},
        [](const std::optional<std::vector<std::uint8_t>>&) { return std::optional<Failure>{}; },std::move(inject)};
}
LoadOptions restartLoadOptions() { return options(); }

// Keep the actual reparse point above the tested leaf directory.
struct JunctionHandle final {
    explicit JunctionHandle(HANDLE value) : value(value) {}
    JunctionHandle(const JunctionHandle&) = delete;
    JunctionHandle& operator=(const JunctionHandle&) = delete;
    ~JunctionHandle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    HANDLE value;
};

HANDLE openJunctionDirectory(const std::filesystem::path& path, DWORD access, DWORD flags) {
    return CreateFileW(path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | flags, nullptr);
}

bool ordinaryDirectory(const std::filesystem::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY;
}

bool directLocalNtfs(const std::filesystem::path& path) {
    if (!ordinaryDirectory(path)) return false;
    const auto volume = path.root_path();
    std::array<wchar_t, 16> fileSystem{};
    if (GetDriveTypeW(volume.c_str()) != DRIVE_FIXED ||
        !GetVolumeInformationW(volume.c_str(), nullptr, 0, nullptr, nullptr, nullptr,
            fileSystem.data(), static_cast<DWORD>(fileSystem.size())) ||
        std::wstring_view(fileSystem.data()) != L"NTFS") return false;
    JunctionHandle handle(openJunctionDirectory(path, FILE_READ_ATTRIBUTES, FILE_FLAG_OPEN_REPARSE_POINT));
    std::array<wchar_t, MAX_PATH> resolved{};
    const auto length = GetFinalPathNameByHandleW(handle.value, resolved.data(),
        static_cast<DWORD>(resolved.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    return length > 0 && length < resolved.size() &&
        std::wstring_view(resolved.data(), length) == L"\\\\?\\" + path.native();
}

DWORD setMountPoint(const std::filesystem::path& alias, const std::filesystem::path& target) {
    // Mount-point form of REPARSE_DATA_BUFFER. Offsets and lengths are in bytes.
    struct MountPointData final {
        DWORD tag{IO_REPARSE_TAG_MOUNT_POINT};
        WORD dataLength{}, reserved{}, substituteOffset{}, substituteLength{}, printOffset{}, printLength{};
        std::array<wchar_t, 2 * MAX_PATH + 8> names{};
    } data;
    constexpr auto headerBytes = offsetof(MountPointData, names);
    constexpr std::size_t commonHeaderBytes = 8;
    static_assert(headerBytes == 16);
    const auto substitute = L"\\??\\" + target.native();
    const auto& print = target.native();
    const auto printIndex = substitute.size() + 1;
    const auto nameCount = printIndex + print.size() + 1;
    if (nameCount > data.names.size()) return ERROR_BUFFER_OVERFLOW;
    std::copy(substitute.begin(), substitute.end(), data.names.begin());
    std::copy(print.begin(), print.end(), data.names.data() + printIndex);
    data.substituteLength = static_cast<WORD>(substitute.size() * sizeof(wchar_t));
    data.printOffset = static_cast<WORD>(printIndex * sizeof(wchar_t));
    data.printLength = static_cast<WORD>(print.size() * sizeof(wchar_t));
    const auto bytes = headerBytes + nameCount * sizeof(wchar_t);
    data.dataLength = static_cast<WORD>(bytes - commonHeaderBytes);

    JunctionHandle handle(openJunctionDirectory(alias, GENERIC_WRITE, FILE_FLAG_OPEN_REPARSE_POINT));
    if (handle.value == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD returned{};
    if (!DeviceIoControl(handle.value, FSCTL_SET_REPARSE_POINT, &data, static_cast<DWORD>(bytes),
            nullptr, 0, &returned, nullptr)) return GetLastError();
    return ERROR_SUCCESS;
}

bool isMountPoint(const std::filesystem::path& alias) {
    JunctionHandle handle(openJunctionDirectory(alias, FILE_READ_ATTRIBUTES, FILE_FLAG_OPEN_REPARSE_POINT));
    FILE_ATTRIBUTE_TAG_INFO info{};
    return GetFileInformationByHandleEx(handle.value, FileAttributeTagInfo, &info, sizeof(info)) &&
        (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ==
            (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT) &&
        info.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT;
}

bool matchesDirectory(const std::filesystem::path& alias, const std::filesystem::path& expected) {
    JunctionHandle reached(openJunctionDirectory(alias, FILE_READ_ATTRIBUTES, 0));
    JunctionHandle direct(openJunctionDirectory(expected, FILE_READ_ATTRIBUTES, FILE_FLAG_OPEN_REPARSE_POINT));
    FILE_ID_INFO actualId{}, directId{};
    return GetFileInformationByHandleEx(reached.value, FileIdInfo, &actualId, sizeof(actualId)) &&
        GetFileInformationByHandleEx(direct.value, FileIdInfo, &directId, sizeof(directId)) &&
        actualId.VolumeSerialNumber == directId.VolumeSerialNumber &&
        std::equal(std::begin(actualId.FileId.Identifier), std::end(actualId.FileId.Identifier),
            std::begin(directId.FileId.Identifier));
}

int runAncestorJunction(const std::filesystem::path& output) {
    if (!directLocalNtfs(output)) {
        std::cerr << "BLOCKED: junction fixture requires an existing direct local NTFS output directory\n";
        return 2;
    }
    GUID id{};
    std::array<wchar_t, 39> guid{};
    if (FAILED(CoCreateGuid(&id)) || StringFromGUID2(id, guid.data(), static_cast<int>(guid.size())) == 0) {
        std::cerr << "BLOCKED: junction fixture identity unavailable\n";
        return 2;
    }
    const auto owned = output / (std::wstring(L"ds08-junction-") + guid.data());
    if (!CreateDirectoryW(owned.c_str(), nullptr)) {
        std::cerr << "BLOCKED: could not create fresh junction fixture root (" << GetLastError() << ")\n";
        return 2;
    }

    const auto target = owned / L"destination", state = target / L"state", alias = owned / L"alias";
    bool targetCreated = false, stateCreated = false, aliasCreated = false;
    auto run = [&] {
        if (!protectedDirectoryAcl(owned) || !(targetCreated = CreateDirectoryW(target.c_str(), nullptr) != FALSE) ||
            !(stateCreated = CreateDirectoryW(state.c_str(), nullptr) != FALSE) || !protectedDirectoryAcl(state)) {
            std::cerr << "BLOCKED: could not prepare private junction fixture directories\n";
            return 2;
        }
        const auto marker = markerFixture(), original = oldFixture(), intended = freshFixture();
        if (marker.empty() || original.empty() || intended.empty() || original == intended ||
            !protectedFile(state / L"enrollment-v1.json", marker) ||
            !protectedFile(state / L"state-v1.json", original)) {
            std::cerr << "FAIL: missing, identical or unwritable junction fixture records\n";
            return 1;
        }
        const auto direct = Load(state, options());
        if (!direct.value || direct.failure || direct.value->state.record != jsonOf(original) ||
            committed(state) != std::map<std::wstring, std::vector<std::uint8_t>>{
                {L"enrollment-v1.json", marker}, {L"state-v1.json", original}}) {
            std::cerr << "FAIL: direct-path positive Load control failed\n";
            return 1;
        }
        const auto baseline = snapshot(state);
        if (!(aliasCreated = CreateDirectoryW(alias.c_str(), nullptr) != FALSE)) {
            std::cerr << "BLOCKED: could not create junction directory (" << GetLastError() << ")\n";
            return 2;
        }
        const auto error = setMountPoint(alias, target);
        if (error != ERROR_SUCCESS) {
            std::cerr << "BLOCKED: host refused NTFS mount-point creation (" << error << ")\n";
            return 2;
        }
        const auto throughAlias = alias / L"state";
        if (!isMountPoint(alias) || !matchesDirectory(alias, target) || !ordinaryDirectory(throughAlias) ||
            !matchesDirectory(throughAlias, state)) {
            std::cerr << "FAIL: mount-point tag or resolved target identity did not match the owned fixture\n";
            return 1;
        }

        bool loadLocked = false;
        auto loadOptions = options();
        loadOptions.afterLockAcquired = [&] { loadLocked = true; };
        const auto loaded = Load(throughAlias, loadOptions);
        const auto expected = Phase::secure_open_read_decode_validate;
        if (!failure(loaded, Category::state_corrupt, expected) || loadLocked ||
            loaded.failure->diagnosticReopen != DiagnosticReopen::not_attempted || snapshot(state) != baseline) {
            std::cerr << "FAIL: ordinary Load through junction did not reject before lock with exact target bytes\n";
            return 1;
        }

        bool publishAdmitted = false;
        auto publishOptions = restartPublishOptions([&](Boundary) { publishAdmitted = true; return false; });
        publishOptions.validateLocked = [&](const std::optional<std::vector<std::uint8_t>>&) {
            publishAdmitted = true;
            return std::optional<Failure>{};
        };
        const auto published = Publish(throughAlias, L"state-v1.json", intended, publishOptions);
        if (published.value || !published.failure || published.failure->category != Category::state_corrupt ||
            published.failure->phase != expected || publishAdmitted ||
            published.failure->diagnosticReopen != DiagnosticReopen::not_attempted || snapshot(state) != baseline) {
            std::cerr << "FAIL: Publish through junction did not reject before lock with exact target bytes\n";
            return 1;
        }
        const auto reopened = Load(state, options());
        if (!reopened.value || reopened.failure || reopened.value->state.record != jsonOf(original) ||
            snapshot(state) != baseline) {
            std::cerr << "FAIL: direct target state changed after junction refusals\n";
            return 1;
        }
        return 0;
    };

    int result = 1;
    try {
        result = run();
    } catch (const std::exception& exception) {
        std::cerr << "FAIL: junction fixture exception: " << exception.what() << "\n";
    }

    // Remove the link itself before touching any direct target name. Cleanup
    // uses only owned paths and a finite list of expected files, never recursion.
    if (!ordinaryDirectory(owned) || (aliasCreated && !RemoveDirectoryW(alias.c_str())) ||
        (targetCreated && !ordinaryDirectory(target)) || (stateCreated && !ordinaryDirectory(state))) {
        std::cerr << "FAIL: could not safely clean the owned junction fixture\n";
        return 1;
    }
    if (stateCreated) {
        for (const auto* name : {L"state-v1.lock", L"state-v1.json", L"enrollment-v1.json"}) {
            if (!DeleteFileW((state / name).c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
                std::cerr << "FAIL: could not clean an owned junction fixture file\n";
                return 1;
            }
        }
        if (!RemoveDirectoryW(state.c_str())) {
            std::cerr << "FAIL: junction target directory did not cleanly empty\n";
            return 1;
        }
    }
    if ((targetCreated && !RemoveDirectoryW(target.c_str())) || !RemoveDirectoryW(owned.c_str())) {
        std::cerr << "FAIL: owned junction fixture root did not cleanly empty\n";
        return 1;
    }
    if (result == 0) {
        std::cout << "PASS: NTFS ancestor junction tag 0xA0000003 and target verified; direct Load succeeded; "
                     "aliased Load/Publish rejected as STATE_CORRUPT/SECURE_OPEN_READ_DECODE_VALIDATE; "
                     "no lock admission or diagnostic reopen, exact target bytes preserved, owned fixture removed\n";
    }
    return result;
}
struct RestartAttributes final {
    std::vector<std::uint8_t> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list{nullptr};
    RestartAttributes()=default; RestartAttributes(const RestartAttributes&)=delete; RestartAttributes& operator=(const RestartAttributes&)=delete;
    ~RestartAttributes() { if(list) DeleteProcThreadAttributeList(list); }
};
// Kill-on-close job: a dead parent cannot leave a surviving child.
struct RestartProcess final {
    HANDLE job{nullptr};
    HANDLE process{INVALID_HANDLE_VALUE};
    HANDLE thread{INVALID_HANDLE_VALUE};
    RestartProcess()=default; RestartProcess(const RestartProcess&)=delete; RestartProcess& operator=(const RestartProcess&)=delete;
    ~RestartProcess() {
        if(job) CloseHandle(job);
        if(thread!=INVALID_HANDLE_VALUE) CloseHandle(thread);
        if(process!=INVALID_HANDLE_VALUE) CloseHandle(process);
    }
    bool start(const std::wstring& command) {
        job=CreateJobObjectW(nullptr,nullptr);
        if(!job) return false;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if(!SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) return false;
        RestartAttributes attributes;
        SIZE_T bytes=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
        if(bytes==0) return false;
        attributes.storage.resize(bytes);
        attributes.list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.storage.data());
        if(!InitializeProcThreadAttributeList(attributes.list,1,0,&bytes)) { attributes.list=nullptr; return false; }
        HANDLE jobList[1]{job};
        if(!UpdateProcThreadAttribute(attributes.list,0,PROC_THREAD_ATTRIBUTE_JOB_LIST,jobList,sizeof(jobList),nullptr,nullptr)) return false;
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb=sizeof(startup);
        startup.StartupInfo.dwFlags=STARTF_USESHOWWINDOW; startup.StartupInfo.wShowWindow=SW_HIDE;
        startup.lpAttributeList=attributes.list;
        PROCESS_INFORMATION info{};
        std::vector<wchar_t> mutableCommand(command.begin(),command.end()); mutableCommand.push_back(L'\0');
        if(!CreateProcessW(nullptr,mutableCommand.data(),nullptr,nullptr,FALSE,
            CREATE_NO_WINDOW|CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT,nullptr,nullptr,&startup.StartupInfo,&info)) return false;
        process=info.hProcess; thread=info.hThread;
        return ResumeThread(thread)!=static_cast<DWORD>(-1);
    }
    // Succeeds only when the process was alive, TerminateProcess succeeded, it exited in bound, and the code is exact.
    bool terminateVerified(DWORD code,DWORD& exitCode) {
        if(process==INVALID_HANDLE_VALUE) return false;
        if(WaitForSingleObject(process,0)==WAIT_OBJECT_0) { GetExitCodeProcess(process,&exitCode); return false; }
        if(!TerminateProcess(process,code)) return false;
        if(WaitForSingleObject(process,5000)!=WAIT_OBJECT_0) return false;
        if(!GetExitCodeProcess(process,&exitCode)) return false;
        return exitCode==code;
    }
};
std::wstring restartExecutable() { std::vector<wchar_t> path(32768); const DWORD n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size())); return n&&n<path.size()?std::wstring(path.data(),n):std::wstring{}; }
std::wstring restartQuote(const std::wstring& value) { return L"\""+value+L"\""; }
// Writer exit codes: 20 setup, 21 publish failed unexpectedly, 22 published without parking, 23 refusal not observed, 24 released.
int restartWriterMain(int argc,wchar_t** argv) {
    if(argc!=8) return 19;
    HANDLE barrier=OpenEventW(EVENT_MODIFY_STATE,FALSE,argv[3]);
    HANDLE release=OpenEventW(SYNCHRONIZE,FALSE,argv[4]);
    if(!barrier||!release) { if(barrier) CloseHandle(barrier); if(release) CloseHandle(release); return 20; }
    const std::filesystem::path dir=argv[2];
    const std::wstring_view point=argv[5], target=argv[6], mode=argv[7];
    const bool refuse=mode==L"refuse";
    const bool marker=target==L"marker";
    const wchar_t* name=marker?L"enrollment-v1.json":L"state-v1.json";
    const auto bytes=marker?markerFixture():freshFixture();
    const Boundary at=point==L"before"?Boundary::before_replace_boundary:point==L"reopen"?Boundary::before_reopen:Boundary::after_replace;
    HANDLE blocker=INVALID_HANDLE_VALUE;
    const auto result=Publish(dir,name,bytes,restartPublishOptions([&](Boundary reached) {
        if(refuse) {
            if constexpr(kHoldDestinationForRefusal) {
                if(reached==Boundary::before_replace_boundary)
                    blocker=CreateFileW((dir/name).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
            }
            return false;
        }
        if(reached!=at) return false;
        if(!SetEvent(barrier)) return true;
        // Parked until the parent's TerminateProcess(91). The parent never signals release.
        return WaitForSingleObject(release,INFINITE)!=WAIT_OBJECT_0;
    }));
    if(refuse) {
        const bool refused=result.failure&&!result.value&&result.failure->category==Category::state_durability_uncertain&&
            result.failure->phase==Phase::publication&&result.failure->diagnosticReopen==DiagnosticReopen::opened&&result.failure->nativeError!=0;
        if(!refused||blocker==INVALID_HANDLE_VALUE) return 23;
        // The typed refusal is recorded; the process parks with the blocker still held until killed.
        SetEvent(barrier);
        WaitForSingleObject(release,INFINITE);
        return 24;
    }
    return result.failure?21:22;
}
// Reader exit codes: 60 exact old record, 61 exact new record, 200+category*16+phase typed failure, 30 other bytes, 32/33 malformed result.
int restartLoadMain(int argc,wchar_t** argv) {
    if(argc!=3) return 19;
    const std::filesystem::path dir=argv[2];
    const auto result=Load(dir,restartLoadOptions());
    if(result.failure) return result.value?32:restartFailureCode(result.failure->category,result.failure->phase);
    if(!result.value) return 33;
    const auto disk=read(dir/L"state-v1.json");
    const auto& record=result.value->state.record;
    if(disk==oldFixture()&&record==jsonOf(oldFixture())) return kRestartOldCode;
    if(disk==freshFixture()&&record==jsonOf(freshFixture())) return kRestartNewCode;
    return 30;
}
int restartChildMain(int argc,wchar_t** argv) {
    const std::wstring_view mode=argv[1];
    if(mode==L"--restart-writer") return restartWriterMain(argc,argv);
    if(mode==L"--restart-load") return restartLoadMain(argc,argv);
    return 19;
}
enum class RestartTarget { marker, state };
enum class RestartFixture { none, markerOnly, markerAndOld };
enum class Committed { absent, old, fresh };
struct RestartCase final {
    const wchar_t* name;
    RestartTarget target;
    const wchar_t* point;
    bool refuse;
    RestartFixture fixture;
    std::vector<DWORD> accepted;
    bool markerPresent;
    std::vector<Committed> state;
};
bool committedIs(const std::map<std::wstring,std::vector<std::uint8_t>>& now,const wchar_t* name,Committed want,
                 const std::vector<std::uint8_t>& oldBytes,const std::vector<std::uint8_t>& freshBytes) {
    const auto found=now.find(name);
    if(want==Committed::absent) return found==now.end();
    if(found==now.end()) return false;
    return found->second==(want==Committed::old?oldBytes:freshBytes);
}
// Returns 0 PASS, 1 FAIL, 2 BLOCKED (fixture or host setup).
int runRestartCase(const std::filesystem::path& root,unsigned serial,const RestartCase& c) {
    const auto dir=root/(L"restart-"+std::to_wstring(serial));
    const auto marker=markerFixture(), oldBytes=oldFixture(), freshBytes=freshFixture();
    bool fixture=protectedDirectory(dir);
    if(fixture&&c.fixture!=RestartFixture::none) fixture=protectedFile(dir/L"enrollment-v1.json",marker);
    if(fixture&&c.fixture==RestartFixture::markerAndOld) fixture=protectedFile(dir/L"state-v1.json",oldBytes);
    if(!fixture) { std::wcerr<<L"BLOCKED: restart fixture setup; case="<<c.name<<L"\n"; return 2; }
    const std::wstring event=L"Local\\MotchiNativeTufRestart-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(serial);
    // An event that already exists could be signalled and fake the checkpoint.
    HANDLE barrier=CreateEventW(nullptr,TRUE,FALSE,event.c_str());
    const bool barrierExisted=barrier&&GetLastError()==ERROR_ALREADY_EXISTS;
    HANDLE release=CreateEventW(nullptr,TRUE,FALSE,(event+L"-release").c_str());
    const bool releaseExisted=release&&GetLastError()==ERROR_ALREADY_EXISTS;
    if(!barrier||!release||barrierExisted||releaseExisted) {
        if(barrier) CloseHandle(barrier);
        if(release) CloseHandle(release);
        std::wcerr<<L"BLOCKED: restart event setup; case="<<c.name<<L"\n"; return 2;
    }
    const std::wstring exe=restartExecutable();
    RestartProcess writer;
    const bool started=writer.start(restartQuote(exe)+L" --restart-writer "+restartQuote(dir.wstring())+L" "+restartQuote(event)+
        L" "+restartQuote(event+L"-release")+L" "+c.point+L" "+(c.target==RestartTarget::marker?L"marker":L"state")+L" "+(c.refuse?L"refuse":L"publish"));
    bool parked=false;
    DWORD writerExit=DWORD(-1);
    if(started) { HANDLE objects[2]{barrier,writer.process}; parked=WaitForMultipleObjects(2,objects,FALSE,kRestartReadTimeoutMs)==WAIT_OBJECT_0; }
    const bool killed=started&&writer.terminateVerified(kRestartKillCode,writerExit);
    CloseHandle(release); CloseHandle(barrier);
    if(!parked||!killed) { std::wcerr<<L"FAIL: "<<c.name<<L": writer did not park and die with code 91; exit="<<writerExit<<L"\n"; return 1; }
    // What the dead writer left behind, taken before any Load can change it.
    const auto atDeath=committed(dir);
    RestartProcess reader;
    if(!reader.start(restartQuote(exe)+L" --restart-load "+restartQuote(dir.wstring()))) { std::wcerr<<L"FAIL: "<<c.name<<L": reader launch failed\n"; return 1; }
    if(WaitForSingleObject(reader.process,kRestartReadTimeoutMs)!=WAIT_OBJECT_0) {
        DWORD ignored=0; reader.terminateVerified(92,ignored);
        std::wcerr<<L"FAIL: "<<c.name<<L": fresh load timed out\n"; return 1;
    }
    DWORD readerExit=DWORD(-1);
    GetExitCodeProcess(reader.process,&readerExit);
    if(std::find(c.accepted.begin(),c.accepted.end(),readerExit)==c.accepted.end()) {
        std::wcerr<<L"FAIL: "<<c.name<<L": fresh Load exit "<<readerExit<<L" not accepted\n"; return 1;
    }
    const auto markerFound=atDeath.find(L"enrollment-v1.json");
    const bool markerOk=c.markerPresent?(markerFound!=atDeath.end()&&markerFound->second==marker):markerFound==atDeath.end();
    bool stateOk=false;
    DWORD expectedExit=0;
    for(const auto choice:c.state) {
        if(!committedIs(atDeath,L"state-v1.json",choice,oldBytes,freshBytes)) continue;
        stateOk=true;
        expectedExit=choice==Committed::old?kRestartOldCode:choice==Committed::fresh?kRestartNewCode:
            restartFailureCode(Category::state_missing,Phase::locked_read);
    }
    if(!markerOk||!stateOk) { std::wcerr<<L"FAIL: "<<c.name<<L": committed bytes not exact after writer death\n"; return 1; }
    if(readerExit!=expectedExit) { std::wcerr<<L"FAIL: "<<c.name<<L": fresh Load exit "<<readerExit<<L" does not match the bytes on disk\n"; return 1; }
    if(committed(dir)!=atDeath) { std::wcerr<<L"FAIL: "<<c.name<<L": Load changed committed bytes\n"; return 1; }
    std::wcout<<L"PASS: "<<c.name<<L" (fresh Load exit "<<readerExit<<L")\n";
    return 0;
}
int runRestartCases(const std::filesystem::path& root) {
    using F=RestartFixture; using T=RestartTarget; using C=Committed;
    const std::vector<RestartCase> cases{
        {L"1 state replacement killed before replacement",T::state,L"before",false,F::markerAndOld,{kRestartOldCode},true,{C::old}},
        {L"2 state replacement killed after replacement",T::state,L"after",false,F::markerAndOld,{kRestartOldCode,kRestartNewCode},true,{C::old,C::fresh}},
        {L"3 state replacement killed before reopen",T::state,L"reopen",false,F::markerAndOld,{kRestartOldCode,kRestartNewCode},true,{C::old,C::fresh}},
        {L"4 enrollment marker killed before publication",T::marker,L"before",false,F::none,{restartFailureCode(Category::state_missing,Phase::locked_read)},false,{C::absent}},
        {L"5 enrollment marker killed after publication",T::marker,L"after",false,F::none,{restartFailureCode(Category::state_missing,Phase::locked_read)},true,{C::absent}},
        {L"6 enrollment marker killed before reopen",T::marker,L"reopen",false,F::none,{restartFailureCode(Category::state_missing,Phase::locked_read)},true,{C::absent}},
        {L"7 record killed before replacement",T::state,L"before",false,F::markerOnly,{restartFailureCode(Category::state_missing,Phase::locked_read)},true,{C::absent}},
        {L"8 record killed after replacement",T::state,L"after",false,F::markerOnly,{kRestartNewCode},true,{C::fresh}},
        {L"9 record killed before reopen",T::state,L"reopen",false,F::markerOnly,{kRestartNewCode},true,{C::fresh}},
        {L"10 replacement refused then killed",T::state,L"before",true,F::markerAndOld,{kRestartOldCode},true,{C::old}},
    };
    unsigned serial=100;
    for(const auto& c:cases) {
        const int rc=runRestartCase(root,++serial,c);
        if(rc!=0) return rc;
    }
    return 0;
}
}

int wmain(int argc,wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX);
    if (argc == 2 && std::wstring_view(argv[1]) == L"--ancestor-junction")
        return runAncestorJunction(std::filesystem::current_path() / L"out");
    if(argc>1) return restartChildMain(argc,argv);
    unsigned id=0; auto root=std::filesystem::current_path()/L"out"/L"native-tuf-transaction"/std::to_wstring(GetCurrentProcessId());
    const auto missing=caseDir(root,++id);
    if(!protectedDirectory(missing)) { std::cout<<"BLOCKED: removed-directory fixture ACL setup\n"; return 2; }
    std::filesystem::remove_all(missing);
    auto missingResult=Load(missing,options());
    if(!failure(missingResult,Category::state_missing,Phase::locked_read)||std::filesystem::exists(missing)) { std::cerr<<"removed environment directory did not remain absent STATE_MISSING/LOCKED_READ\n"; return 1; }
    const auto dir=caseDir(root,++id);
    if(!protectedDirectory(dir)) { std::cout<<"BLOCKED: protected directory ACL setup\n"; return 2; }
    const auto marker=read(fixtures/L"enrollment"/L"valid"/L"marker.json"), record=read(fixtures/L"valid"/L"minimal.json");
    if(!unchangedFailure(dir,options(),Category::state_missing,Phase::locked_read)) { std::cerr<<"empty store did not return STATE_MISSING/LOCKED_READ\n"; return 1; }
    const auto markerOnly=caseDir(root,++id); if(!protectedDirectory(markerOnly)||!protectedFile(markerOnly/L"enrollment-v1.json",marker)||!unchangedFailure(markerOnly,options(),Category::state_missing,Phase::locked_read)) { std::cerr<<"marker without record classification failed\n"; return 1; }
    const auto recordOnly=caseDir(root,++id); if(!protectedDirectory(recordOnly)||!protectedFile(recordOnly/L"state-v1.json",record)||!unchangedFailure(recordOnly,options(),Category::state_corrupt,Phase::secure_open_read_decode_validate)) { std::cerr<<"record without marker classification failed\n"; return 1; }
    if(!protectedFile(dir/L"enrollment-v1.json",marker)||!protectedFile(dir/L"state-v1.json",record)) { std::cerr<<"fixture setup failed\n"; return 2; }
    const auto before=snapshot(dir);
    const auto committedBefore=committed(dir);
    const auto loaded=Load(dir,options());
    if(!loaded.value||loaded.failure||snapshot(dir)!=before) { std::cerr<<"valid load failed or changed any persisted file bytes\n"; return 1; }
    auto wrong=options(); wrong.requestedEnvironment="staging";
    const auto wrongResult=Load(dir,wrong);
    if(!failure(wrongResult,Category::state_binding,Phase::operation_binding)||committed(dir)!=committedBefore) { std::cerr<<"wrong environment was not STATE_BINDING/OPERATION_BINDING\n"; return 1; }
    auto emptyEnvironment=options(); emptyEnvironment.requestedEnvironment.clear();
    if(!failure(Load(dir,emptyEnvironment),Category::state_binding,Phase::operation_binding)||committed(dir)!=committedBefore) { std::cerr<<"empty requested environment bypassed operation binding\n"; return 1; }
    auto rotateOnly=options(); rotateOnly.authenticatedRootChain.push_back({2,std::string(64,'b'),3000});
    if(!failure(Load(dir,rotateOnly),Category::state_binding,Phase::operation_binding)||committed(dir)!=committedBefore) { std::cerr<<"ordinary load accepted a RotateRootOnly state\n"; return 1; }
    const auto wrongCurrentRoot=caseDir(root,++id);
    if(!writePair(wrongCurrentRoot,marker,read(fixtures/L"invalid"/L"wrong_root--binding.json"))||!unchangedFailure(wrongCurrentRoot,options(),Category::state_binding,Phase::operation_binding)) { std::cerr<<"wrong current record root was not STATE_BINDING\n"; return 1; }
    auto wrongRoot=options(); wrongRoot.authenticatedRootChain.front().length++;
    if(!failure(Load(dir,wrongRoot),Category::state_binding,Phase::operation_binding)||committed(dir)!=committedBefore) { std::cerr<<"wrong current/initial root binding was not STATE_BINDING\n"; return 1; }
    const auto corrupt=caseDir(root,++id); if(!writePair(corrupt,marker,{'{'} )||!unchangedFailure(corrupt,options(),Category::state_corrupt,Phase::secure_open_read_decode_validate)) { std::cerr<<"corrupt/truncated input was accepted\n"; return 1; }
    const auto malformed=caseDir(root,++id); if(!writePair(malformed,marker,{'x','x','x'})||!unchangedFailure(malformed,options(),Category::state_corrupt,Phase::secure_open_read_decode_validate)) { std::cerr<<"corrupt input was accepted\n"; return 1; }
    const auto oversizedRecord=caseDir(root,++id); if(!writePair(oversizedRecord,marker,std::vector<std::uint8_t>(65537,' '))||!unchangedFailure(oversizedRecord,options(),Category::state_corrupt,Phase::secure_open_read_decode_validate)) { std::cerr<<"oversized record was accepted\n"; return 1; }
    const auto oversizedMarker=caseDir(root,++id); if(!protectedDirectory(oversizedMarker)||!protectedFile(oversizedMarker/L"enrollment-v1.json",std::vector<std::uint8_t>(513,' '))||!protectedFile(oversizedMarker/L"state-v1.json",record)||!unchangedFailure(oversizedMarker,options(),Category::state_corrupt,Phase::secure_open_read_decode_validate)) { std::cerr<<"oversized marker was accepted\n"; return 1; }
    auto implausible=options(); implausible.trustedNowUnixNano=[]{return std::optional<std::int64_t>{1800000000000000001LL};};
    if(!unchangedFailure(dir,implausible,Category::clock_untrusted,Phase::clock_evaluation)) { std::cerr<<"implausible live clock accepted\n"; return 1; }
    auto regressing=options(); regressing.trustedNowUnixNano=[]{return std::optional<std::int64_t>{1790000000000000000LL};};
    if(!unchangedFailure(dir,regressing,Category::clock_untrusted,Phase::clock_evaluation)) { std::cerr<<"excessively regressing live clock accepted\n"; return 1; }
    const auto expiring=caseDir(root,++id); const auto populated=read(fixtures/L"valid"/L"populated.json");
    if(!writePair(expiring,marker,populated)) return 2;
    auto atExpiry=options(); atExpiry.trustedNowUnixNano=[]{return std::optional<std::int64_t>{1798547400000000000LL};};
    if(!unchangedFailure(expiring,atExpiry,Category::expired,Phase::clock_evaluation)) { std::cerr<<"applicability expiry equality accepted\n"; return 1; }
    // An expiry far outside the nanosecond range is expired, not wrapped into the future.
    const auto ancient=caseDir(root,++id); auto ancientBytes=populated;
    {
        std::string text(ancientBytes.begin(),ancientBytes.end());
        const std::string key="\"applicabilityExpiresAt\":\"";
        const auto at=text.find(key);
        if(at==std::string::npos) { std::cerr<<"fixture has no applicability expiry\n"; return 1; }
        for(auto next=at;next!=std::string::npos;next=text.find(key,next+1)) text.replace(next+key.size(),20,"1500-01-01T00:00:00Z");
        ancientBytes.assign(text.begin(),text.end());
    }
    if(!writePair(ancient,marker,ancientBytes)) return 2;
    if(!unchangedFailure(ancient,options(),Category::expired,Phase::clock_evaluation)) { std::cerr<<"expiry outside the nanosecond range was not EXPIRED\n"; return 1; }
    // Caller code must not run after the final identity checks: replace the marker on the last
    // cancellation call and require refusal.
    const auto lateSwap=caseDir(root,++id); if(!writePair(lateSwap,marker,record)) return 2;
    unsigned calls=0; auto counting=options(); counting.cancelled=[&]{ ++calls; return false; };
    if(!Load(lateSwap,counting).value||calls==0) { std::cerr<<"counting load failed\n"; return 1; }
    const unsigned lastCall=calls; unsigned seen=0; bool swappedLate=false; auto swapping=options();
    swapping.cancelled=[&]{
        if(++seen==lastCall) {
            std::error_code moved;
            std::filesystem::rename(lateSwap/L"enrollment-v1.json",lateSwap/L"marker-old.json",moved);
            swappedLate=!moved&&protectedFile(lateSwap/L"enrollment-v1.json",marker);
        }
        return false;
    };
    const auto lateResult=Load(lateSwap,swapping);
    if(!swappedLate||!failure(lateResult,Category::state_corrupt,Phase::secure_open_read_decode_validate)) { std::cerr<<"marker replaced by the last caller callback was accepted\n"; return 1; }
    const auto cancelled=caseDir(root,++id); if(!protectedDirectory(cancelled)) return 2; auto cancelOptions=options(); cancelOptions.cancelled=[]{return true;};
    if(!unchangedFailure(cancelled,cancelOptions,Category::state_timeout,Phase::locked_read)||std::filesystem::exists(cancelled/L"state-v1.lock")) { std::cerr<<"pre-admission cancellation created lock or was not STATE_TIMEOUT/LOCKED_READ\n"; return 1; }
    auto elapsed=options(); elapsed.deadline=std::chrono::steady_clock::now()-std::chrono::milliseconds(1);
    if(!unchangedFailure(cancelled,elapsed,Category::state_timeout,Phase::locked_read)||std::filesystem::exists(cancelled/L"state-v1.lock")) { std::cerr<<"expired pre-admission deadline created lock\n"; return 1; }
    auto lateDecode=options(); lateDecode.requestedEnvironment="staging"; bool cancelledInDecode=false; lateDecode.cancelled=[&]{return cancelledInDecode;};
    lateDecode.afterDecode=[&]{cancelledInDecode=true;};
    if(!unchangedFailure(dir,lateDecode,Category::state_timeout,Phase::locked_read)) { std::cerr<<"deadline/cancellation crossed in failed binding without timeout result\n"; return 1; }
    const auto contended=caseDir(root,++id); if(!writePair(contended,marker,record)) return 2;
    std::mutex lockMutex; std::condition_variable lockCv; bool lockAcquired=false,releaseLock=false;
    auto lockHolder=options(); lockHolder.afterLockAcquired=[&]{ std::unique_lock guard(lockMutex); lockAcquired=true; lockCv.notify_all(); lockCv.wait(guard,[&]{return releaseLock;}); };
    Result<Loaded> holderResult; std::thread holder([&]{holderResult=Load(contended,lockHolder);});
    bool acquired{}; { std::unique_lock guard(lockMutex); acquired=lockCv.wait_for(guard,std::chrono::seconds(2),[&]{return lockAcquired;}); }
    if(!acquired) { { std::lock_guard guard(lockMutex); releaseLock=true; } lockCv.notify_all(); holder.join(); std::cout<<"BLOCKED: adapter lock acquisition fixture\n"; return 2; }
    auto timed=options(); timed.deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(60);
    const bool contentionOk=unchangedFailure(contended,timed,Category::state_timeout,Phase::locked_read);
    { std::lock_guard guard(lockMutex); releaseLock=true; } lockCv.notify_all(); holder.join();
    if(!contentionOk||!holderResult.value) { std::cerr<<"adapter writer contention/deadline was not STATE_TIMEOUT with unchanged bytes\n"; return 1; }
    const auto sharing=caseDir(root,++id); if(!writePair(sharing,marker,record)) return 2;
    HANDLE writer=CreateFileW((sharing/L"state-v1.json").c_str(),GENERIC_WRITE,FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(writer==INVALID_HANDLE_VALUE) { std::cout<<"BLOCKED: record writer fixture open\n"; return 2; }
    const bool sharingIo=unchangedFailure(sharing,options(),Category::state_io,Phase::locked_read); CloseHandle(writer);
    if(!sharingIo) { std::cerr<<"record sharing violation was not STATE_IO/LOCKED_READ\n"; return 1; }
    const auto badMarker=caseDir(root,++id); if(!writePair(badMarker,{'x'},record)) return 2;
    writer=CreateFileW((badMarker/L"state-v1.json").c_str(),GENERIC_WRITE,FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(writer==INVALID_HANDLE_VALUE) { std::cout<<"BLOCKED: malformed-marker writer fixture open\n"; return 2; }
    const bool markerWins=unchangedFailure(badMarker,options(),Category::state_corrupt,Phase::secure_open_read_decode_validate); CloseHandle(writer);
    if(!markerWins) { std::cerr<<"record I/O failure incorrectly preceded malformed marker validation\n"; return 1; }
    const auto swapped=caseDir(root,++id); if(!writePair(swapped,marker,record)) return 2;
    auto swapOptions=options(); bool markerReplaced=false;
    swapOptions.afterMarkerRead=[&]{
        std::filesystem::rename(swapped/L"enrollment-v1.json",swapped/L"marker-old.json");
        markerReplaced=protectedFile(swapped/L"enrollment-v1.json",marker);
    };
    const auto swapResult=Load(swapped,swapOptions);
    if(!markerReplaced||!failure(swapResult,Category::state_corrupt,Phase::secure_open_read_decode_validate)||committed(swapped)!=std::map<std::wstring,std::vector<std::uint8_t>>{{L"enrollment-v1.json",marker},{L"state-v1.json",record}}) {
        std::cerr<<"marker name swap during record read was accepted or changed committed bytes\n"; return 1;
    }
    const auto acl=caseDir(root,++id); if(!writePair(acl,marker,record)) return 2;
    if(SetNamedSecurityInfoW(const_cast<LPWSTR>((acl/L"state-v1.json").c_str()),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,nullptr,nullptr)==ERROR_SUCCESS) {
        if(!unchangedFailure(acl,options(),Category::state_corrupt,Phase::secure_open_read_decode_validate)) { std::cerr<<"invalid ACL was accepted\n"; return 1; }
    } else std::cout<<"BLOCKED: host refused ACL mutation fixture\n";
    const auto link=caseDir(root,++id); if(!protectedDirectory(link)) return 2; const auto linkTarget=link/L"target"; if(!protectedFile(linkTarget,record)) return 2;
    if(!CreateSymbolicLinkW((link/L"state-v1.json").c_str(),linkTarget.c_str(),SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) std::cout<<"BLOCKED: host refused reparse fixture\n";
    else { if(!protectedFile(link/L"enrollment-v1.json",marker)||!unchangedFailure(link,options(),Category::state_corrupt,Phase::secure_open_read_decode_validate)) { std::cerr<<"reparse file was accepted\n"; return 1; } }
    if(const int restart=runRestartCases(root); restart!=0) return restart;
    std::filesystem::remove_all(root);
    std::cout<<"native startup load transaction PASS; reparse fixture BLOCKED by host policy where applicable\n";
    return 0;
}
