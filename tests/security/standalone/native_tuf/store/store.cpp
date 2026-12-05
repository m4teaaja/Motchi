#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <aclapi.h>
#include <objbase.h>
#include <shlobj.h>
#include <sddl.h>

#include "store.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

namespace motchi::native_tuf::store {
namespace {
struct Handle final {
    HANDLE value{INVALID_HANDLE_VALUE};
    Handle() = default;
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { if (value != INVALID_HANDLE_VALUE && value != nullptr) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) { if (value != INVALID_HANDLE_VALUE && value != nullptr) CloseHandle(value); value=std::exchange(other.value,INVALID_HANDLE_VALUE); }
        return *this;
    }
    explicit operator bool() const noexcept { return value != INVALID_HANDLE_VALUE && value != nullptr; }
};
struct Identity final { ULONGLONG volume{}; FILE_ID_128 id{}; };
Failure failure(Category c, Phase p, DiagnosticReopen diagnostic=DiagnosticReopen::not_attempted, std::uint32_t nativeError=0) { return {c,p,diagnostic,nativeError}; }
bool sameId(const Identity& a, const Identity& b) {
    return a.volume==b.volume && std::equal(std::begin(a.id.Identifier),std::end(a.id.Identifier),std::begin(b.id.Identifier));
}
std::optional<Identity> identity(HANDLE h) {
    FILE_ID_INFO info{};
    if (!GetFileInformationByHandleEx(h,FileIdInfo,&info,sizeof(info))) return std::nullopt;
    return Identity{info.VolumeSerialNumber,info.FileId};
}
bool singleLink(HANDLE h) {
    FILE_STANDARD_INFO info{};
    return GetFileInformationByHandleEx(h,FileStandardInfo,&info,sizeof(info)) && info.NumberOfLinks==1;
}
bool noReparse(HANDLE h, bool directory) {
    FILE_ATTRIBUTE_TAG_INFO info{};
    return GetFileInformationByHandleEx(h,FileAttributeTagInfo,&info,sizeof(info)) &&
        (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)==0 &&
        ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)!=0)==directory;
}
bool localNtfs(const std::filesystem::path& path) {
    std::array<wchar_t,MAX_PATH> volume{};
    if (!GetVolumePathNameW(path.c_str(),volume.data(),static_cast<DWORD>(volume.size()))) return false;
    std::array<wchar_t,MAX_PATH> fs{};
    if (!GetVolumeInformationW(volume.data(),nullptr,0,nullptr,nullptr,nullptr,fs.data(),static_cast<DWORD>(fs.size()))) return false;
    return _wcsicmp(fs.data(),L"NTFS")==0 && GetDriveTypeW(volume.data())==DRIVE_FIXED;
}
bool currentUserSid(PSID& sid, std::vector<std::uint8_t>& storage) {
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&raw)) return false;
    Handle token(raw);
    DWORD size{};
    GetTokenInformation(token.value,TokenUser,nullptr,0,&size);
    if (GetLastError()!=ERROR_INSUFFICIENT_BUFFER || size==0) return false;
    storage.resize(size);
    if (!GetTokenInformation(token.value,TokenUser,storage.data(),size,&size)) return false;
    sid=reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid;
    return IsValidSid(sid)!=FALSE;
}
bool exactAcl(HANDLE h) {
    PACL dacl{};
    PSID owner{};
    PSECURITY_DESCRIPTOR descriptor{};
    if (GetSecurityInfo(h,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION|PROTECTED_DACL_SECURITY_INFORMATION,
        &owner,nullptr,&dacl,nullptr,&descriptor)!=ERROR_SUCCESS) return false;
    std::unique_ptr<void, decltype(&LocalFree)> guard(descriptor,LocalFree);
    if (!dacl || dacl->AceCount!=2) return false;
    SECURITY_DESCRIPTOR_CONTROL control{}; DWORD revision{};
    if (!GetSecurityDescriptorControl(descriptor,&control,&revision) || (control&SE_DACL_PROTECTED)==0) return false;
    std::vector<std::uint8_t> userBytes;
    PSID user{};
    if (!currentUserSid(user,userBytes)) return false;
    if (!owner || !EqualSid(owner,user)) return false;
    std::array<std::uint8_t,SECURITY_MAX_SID_SIZE> systemBytes{};
    DWORD systemSize=static_cast<DWORD>(systemBytes.size());
    if (!CreateWellKnownSid(WinLocalSystemSid,nullptr,systemBytes.data(),&systemSize)) return false;
    PSID system=systemBytes.data();
    bool sawUser=false,sawSystem=false;
    for (DWORD i=0;i<dacl->AceCount;++i) {
        void* rawAce{};
        if (!GetAce(dacl,i,&rawAce)) return false;
        auto* header=static_cast<ACE_HEADER*>(rawAce);
        if (header->AceType!=ACCESS_ALLOWED_ACE_TYPE) return false;
        auto* ace=static_cast<ACCESS_ALLOWED_ACE*>(rawAce);
        PSID aceSid=&ace->SidStart;
        if (ace->Mask!=FILE_ALL_ACCESS || (ace->Header.AceFlags & (OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE|INHERIT_ONLY_ACE|INHERITED_ACE))!=0) return false;
        if (EqualSid(aceSid,user)) { if (sawUser) return false; sawUser=true; }
        else if (EqualSid(aceSid,system)) { if (sawSystem) return false; sawSystem=true; }
        else return false;
    }
    return sawUser && sawSystem;
}
Handle createProtected(const std::filesystem::path& path,DWORD access,DWORD share,DWORD flags) {
    std::vector<std::uint8_t> userBytes;
    PSID user{};
    if(!currentUserSid(user,userBytes)) { SetLastError(ERROR_INVALID_OWNER); return {}; }
    std::array<std::uint8_t,SECURITY_MAX_SID_SIZE> systemBytes{};
    DWORD systemSize=static_cast<DWORD>(systemBytes.size());
    if(!CreateWellKnownSid(WinLocalSystemSid,nullptr,systemBytes.data(),&systemSize)) return {};
    EXPLICIT_ACCESSW entries[2]{};
    for(auto& entry:entries) {
        entry.grfAccessPermissions=FILE_ALL_ACCESS;
        entry.grfAccessMode=SET_ACCESS;
        entry.grfInheritance=NO_INHERITANCE;
        entry.Trustee.TrusteeForm=TRUSTEE_IS_SID;
        entry.Trustee.TrusteeType=TRUSTEE_IS_USER;
    }
    entries[0].Trustee.ptstrName=static_cast<LPWSTR>(user);
    entries[1].Trustee.ptstrName=reinterpret_cast<LPWSTR>(systemBytes.data());
    PACL acl{};
    if(SetEntriesInAclW(2,entries,nullptr,&acl)!=ERROR_SUCCESS) return {};
    std::unique_ptr<void,decltype(&LocalFree)> aclGuard(acl,LocalFree);
    SECURITY_DESCRIPTOR descriptor{};
    if(!InitializeSecurityDescriptor(&descriptor,SECURITY_DESCRIPTOR_REVISION) ||
       !SetSecurityDescriptorDacl(&descriptor,TRUE,acl,FALSE) ||
       !SetSecurityDescriptorControl(&descriptor,SE_DACL_PROTECTED,SE_DACL_PROTECTED)) return {};
    SECURITY_ATTRIBUTES attributes{sizeof(attributes),&descriptor,FALSE};
    return Handle(CreateFileW(path.c_str(),access,share,&attributes,CREATE_NEW,flags,nullptr));
}
Handle openPath(const std::filesystem::path& p, DWORD access, DWORD share, DWORD creation, DWORD flags) {
    return Handle(CreateFileW(p.c_str(),access,share,nullptr,creation,flags,nullptr));
}
bool directoryPathMatchesHandle(const std::filesystem::path& path,HANDLE directory) {
    std::array<wchar_t,32768> resolved{};
    const DWORD length=GetFinalPathNameByHandleW(directory,resolved.data(),static_cast<DWORD>(resolved.size()),
        FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    if(length==0||length>=resolved.size()) return false;
    std::wstring requested=std::filesystem::absolute(path).lexically_normal().wstring();
    if(requested.rfind(L"\\\\?\\",0)!=0) requested=L"\\\\?\\"+requested;
    while(requested.size()>7 && requested.back()==L'\\') requested.pop_back();
    std::wstring actual(resolved.data(),length);
    while(actual.size()>7 && actual.back()==L'\\') actual.pop_back();
    return _wcsicmp(requested.c_str(),actual.c_str())==0;
}
bool deadlinePassed(const LoadOptions& options,std::chrono::steady_clock::time_point deadline) {
    return (options.cancelled&&options.cancelled())||std::chrono::steady_clock::now()>=deadline;
}
// Whole seconds: nanoseconds overflow int64 for years outside 1678..2262.
std::optional<std::int64_t> expiryUnixSeconds(std::string_view value) {
    if(value.size()!=20||value[4]!='-'||value[7]!='-'||value[10]!='T'||value[13]!=':'||value[16]!=':'||value[19]!='Z') return std::nullopt;
    const auto number=[&](std::size_t at,std::size_t size)->int { int n=0; for(std::size_t i=0;i<size;++i) { const char c=value[at+i]; if(c<'0'||c>'9') return -1; n=n*10+c-'0'; } return n; };
    using namespace std::chrono;
    const year_month_day date{year{number(0,4)},month{static_cast<unsigned>(number(5,2))},day{static_cast<unsigned>(number(8,2))}};
    const int hour=number(11,2),minute=number(14,2),second=number(17,2);
    if(!date.ok()||hour>23||minute>59||second>59||hour<0||minute<0||second<0) return std::nullopt;
    const auto time=sys_days{date}+hours{hour}+minutes{minute}+seconds{second};
    return std::optional<std::int64_t>{duration_cast<seconds>(time.time_since_epoch()).count()};
}
bool checkpoint(const PublishOptions& o, Boundary b) { return o.injectFailure && o.injectFailure(b); }
bool cancelledOrExpired(const PublishOptions& o, std::chrono::steady_clock::time_point deadline) { return (o.cancelled && o.cancelled()) || std::chrono::steady_clock::now()>=deadline; }
struct TempCleanup final {
    HANDLE handle{};
    bool boundaryEntered{};
    ~TempCleanup() {
        if(!handle||boundaryEntered) return;
        FILE_DISPOSITION_INFO disposition{TRUE};
        SetFileInformationByHandle(handle,FileDispositionInfo,&disposition,sizeof(disposition));
    }
};
bool writeAll(HANDLE h,const std::vector<std::uint8_t>& bytes) {
    std::size_t done=0;
    while(done<bytes.size()) { DWORD n{}; const DWORD chunk=static_cast<DWORD>((std::min)(bytes.size()-done,static_cast<std::size_t>(1u<<20)));
        if(!WriteFile(h,bytes.data()+done,chunk,&n,nullptr)||n==0)return false; done+=n; }
    return true;
}
// Native rename with POSIX replace semantics. Unlike the Win32 wrapper, which
// returned ERROR_INVALID_PARAMETER for a non-null RootDirectory on this host,
// the native call accepts a destination name relative to the pinned directory
// handle. Layout and flags follow FILE_RENAME_INFORMATION in the Windows Driver
// Kit documentation of NtSetInformationFile (information class 65).
NTSTATUS renameRelative(HANDLE source, HANDLE directory, const std::wstring& name,bool replace) {
    using SetInformation = NTSTATUS (NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, int);
    constexpr int kFileRenameInformationEx = 65;
    constexpr ULONG kReplaceIfExists = 0x1, kPosixSemantics = 0x2;
    constexpr NTSTATUS kUnavailable = static_cast<NTSTATUS>(0xC00000BBL);  // STATUS_NOT_SUPPORTED
    struct Information final { ULONG flags; HANDLE root; ULONG length; WCHAR name[64]; };
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto call = ntdll ? reinterpret_cast<SetInformation>(GetProcAddress(ntdll, "NtSetInformationFile")) : nullptr;
    if (!call || name.empty() || name.size() >= 64) return kUnavailable;
    Information information{};
    information.flags = (replace?kReplaceIfExists:0) | kPosixSemantics;
    information.root = directory;
    information.length = static_cast<ULONG>(name.size() * sizeof(wchar_t));
    std::copy(name.begin(), name.end(), information.name);
    IO_STATUS_BLOCK status{};
    return call(source, &status, &information, static_cast<ULONG>(sizeof(information)), kFileRenameInformationEx);
}
std::wstring randomName() {
    GUID id{}; if (CoCreateGuid(&id)!=S_OK) return {};
    wchar_t text[64]{}; if (StringFromGUID2(id,text,64)==0) return {};
    std::wstring value=L".state-v1-tmp-"; for (const wchar_t c:text) if ((c>=L'0'&&c<=L'9')||(c>=L'a'&&c<=L'f')||(c>=L'A'&&c<=L'F')) value.push_back(c);
    return value;
}
}

Result<std::filesystem::path> ResolveLocalAppData(std::wstring_view environment) {
    if (environment!=L"test" && environment!=L"local" && environment!=L"staging" && environment!=L"production")
        return {{},failure(Category::invalid_input,Phase::request_validation)};
    PWSTR localAppData{};
    if (SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT,nullptr,&localAppData)!=S_OK || !localAppData)
        return {{},failure(Category::state_io,Phase::request_validation)};
    std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> guard(localAppData,CoTaskMemFree);
    const std::filesystem::path base(localAppData);
    return {base/L"Motchi"/L"qa"/L"trust-state"/std::wstring(environment),{}};
}

Result<Published> Publish(const std::filesystem::path& directory,std::wstring_view committedName,
                          const std::vector<std::uint8_t>& intended,const PublishOptions& options) {
    const auto transactionStart=std::chrono::steady_clock::now();
    const auto transactionDeadline=(std::min)(options.deadline,transactionStart+std::chrono::seconds(2));
    if (directory.empty() || (committedName!=L"state-v1.json" && committedName!=L"enrollment-v1.json") || intended.empty() ||
        intended.size()>(committedName==L"state-v1.json"?65536u:512u) || !options.cancelled || !options.clockTrusted || !options.expired || !options.validateLocked)
        return {{},failure(Category::invalid_input,Phase::request_validation)};
    if (!localNtfs(directory)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    Handle dir=openPath(directory,FILE_LIST_DIRECTORY|FILE_ADD_FILE|FILE_DELETE_CHILD|FILE_TRAVERSE|FILE_READ_ATTRIBUTES|READ_CONTROL|SYNCHRONIZE,
        FILE_SHARE_READ|FILE_SHARE_WRITE,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT);
    if (!dir) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if (!noReparse(dir.value,true)||!directoryPathMatchesHandle(directory,dir.value)||!exactAcl(dir.value)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    const auto dirId=identity(dir.value); if(!dirId) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    constexpr DWORD lockFlags=FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH|FILE_FLAG_OVERLAPPED;
    Handle lock=createProtected(directory/L"state-v1.lock",GENERIC_READ|GENERIC_WRITE|READ_CONTROL,
        FILE_SHARE_READ|FILE_SHARE_WRITE,lockFlags);
    DWORD lockOpenError=ERROR_SUCCESS;
    if(!lock) {
        lockOpenError=GetLastError();
        if(lockOpenError!=ERROR_FILE_EXISTS&&lockOpenError!=ERROR_ALREADY_EXISTS)
            return {{},failure(Category::state_io,Phase::locked_read,DiagnosticReopen::not_attempted,lockOpenError)};
        lock=openPath(directory/L"state-v1.lock",GENERIC_READ|GENERIC_WRITE|READ_CONTROL,
            FILE_SHARE_READ|FILE_SHARE_WRITE,OPEN_EXISTING,lockFlags);
        if(!lock) return {{},failure(Category::state_io,Phase::locked_read,DiagnosticReopen::not_attempted,GetLastError())};
        lockOpenError=ERROR_ALREADY_EXISTS;
    }
    if(!directoryPathMatchesHandle(directory,dir.value)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(checkpoint(options,Boundary::after_lock_create)) return {{},failure(Category::state_io,Phase::locked_read)};
    if(lockOpenError==ERROR_ALREADY_EXISTS) {
        if(!noReparse(lock.value,false)||!singleLink(lock.value)||!exactAcl(lock.value)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    } else if(!noReparse(lock.value,false)||!singleLink(lock.value)||!exactAcl(lock.value))
        return {{},failure(Category::state_io,Phase::locked_read)};
    OVERLAPPED ov{};
    for (;;) {
        if (LockFileEx(lock.value,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&ov)) break;
        if (GetLastError()!=ERROR_LOCK_VIOLATION) return {{},failure(Category::state_io,Phase::locked_read,DiagnosticReopen::not_attempted,GetLastError())};
        if (options.cancelled() || std::chrono::steady_clock::now()>=transactionDeadline)
            return {{},failure(Category::state_timeout,Phase::locked_read)};
        Sleep(5);
    }
    struct Unlock final { HANDLE h; OVERLAPPED* o; ~Unlock(){UnlockFileEx(h,0,1,0,o);} } unlock{lock.value,&ov};
    if(cancelledOrExpired(options,transactionDeadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    if(checkpoint(options,Boundary::after_lock)) return {{},failure(Category::state_io,Phase::locked_read)};
    Handle current=openPath(directory/std::wstring(committedName),GENERIC_READ|FILE_READ_ATTRIBUTES|READ_CONTROL,
        FILE_SHARE_READ|FILE_SHARE_DELETE,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN);
    const DWORD currentOpenError=GetLastError();
    if(!directoryPathMatchesHandle(directory,dir.value)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    std::optional<Identity> currentId;
    std::optional<std::vector<std::uint8_t>> currentBytes;
    if(current) {
        if(!noReparse(current.value,false)||!singleLink(current.value)||!exactAcl(current.value)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
        currentId=identity(current.value);
        if(!currentId) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
        FILE_STANDARD_INFO info{};
        if(!GetFileInformationByHandleEx(current.value,FileStandardInfo,&info,sizeof(info))||info.EndOfFile.QuadPart<0||info.EndOfFile.QuadPart>65536)
            return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
        currentBytes.emplace(static_cast<std::size_t>(info.EndOfFile.QuadPart));
        DWORD read{};
        if(!currentBytes->empty()&&(!ReadFile(current.value,currentBytes->data(),static_cast<DWORD>(currentBytes->size()),&read,nullptr)||read!=currentBytes->size()))
            return {{},failure(Category::state_io,Phase::locked_read)};
    } else {
        const DWORD openError=currentOpenError;
        if(openError!=ERROR_FILE_NOT_FOUND && openError!=ERROR_PATH_NOT_FOUND) return {{},failure(Category::state_io,Phase::locked_read)};
    }
    if(cancelledOrExpired(options,transactionDeadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    if(const auto policyFailure=options.validateLocked(currentBytes)) return {{},*policyFailure};
    if(committedName==L"enrollment-v1.json"&&currentBytes) return {{},failure(Category::state_exists,Phase::locked_read)};
    if(cancelledOrExpired(options,transactionDeadline)) return {{},failure(Category::state_timeout,Phase::clock_evaluation)};
    if(!options.clockTrusted()) return {{},failure(Category::clock_untrusted,Phase::clock_evaluation)};
    if(options.expired()) return {{},failure(Category::expired,Phase::clock_evaluation)};
    const std::wstring tempName=randomName(); if(tempName.empty()) return {{},failure(Category::state_io,Phase::publication)};
    Handle temp=createProtected(directory/tempName,GENERIC_READ|GENERIC_WRITE|DELETE|READ_CONTROL,
        FILE_SHARE_READ,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH);
    if(!temp) return {{},failure(Category::state_io,Phase::publication)};
    TempCleanup tempCleanup{temp.value,false};
    if(!noReparse(temp.value,false)||!singleLink(temp.value)||!exactAcl(temp.value)) return {{},failure(Category::state_io,Phase::publication)};
    const auto tempId=identity(temp.value); if(!tempId) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(checkpoint(options,Boundary::after_temp_create)||!writeAll(temp.value,intended)||checkpoint(options,Boundary::after_temp_write)) return {{},failure(Category::state_io,Phase::publication)};
    if(!FlushFileBuffers(temp.value)||checkpoint(options,Boundary::after_temp_flush)) return {{},failure(Category::state_io,Phase::publication)};
    if(checkpoint(options,Boundary::before_replace_checks)) return {{},failure(Category::state_io,Phase::publication)};
    if(cancelledOrExpired(options,transactionDeadline)) return {{},failure(Category::state_timeout,Phase::publication)};
    if(!options.clockTrusted()) return {{},failure(Category::clock_untrusted,Phase::clock_evaluation)};
    if(options.expired()) return {{},failure(Category::expired,Phase::clock_evaluation)};
    const auto nowDir=identity(dir.value), nowTemp=identity(temp.value);
    if(!nowDir||!nowTemp||!sameId(*dirId,*nowDir)||!sameId(*tempId,*nowTemp)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(!directoryPathMatchesHandle(directory,dir.value)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(currentId) {
        Handle check=openPath(directory/std::wstring(committedName),FILE_READ_ATTRIBUTES|READ_CONTROL,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT);
        auto checkId=check?identity(check.value):std::nullopt;
        if(!check||!checkId||!sameId(*currentId,*checkId)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    } else {
        Handle check=openPath(directory/std::wstring(committedName),FILE_READ_ATTRIBUTES|READ_CONTROL,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT);
        if(check) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
        const DWORD checkError=GetLastError();
        if(checkError!=ERROR_FILE_NOT_FOUND&&checkError!=ERROR_PATH_NOT_FOUND) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    }
    if(checkpoint(options,Boundary::before_replace_boundary)) return {{},failure(Category::state_timeout,Phase::publication)};
    if(cancelledOrExpired(options,transactionDeadline)) return {{},failure(Category::state_timeout,Phase::publication)};
    if(!options.clockTrusted()) return {{},failure(Category::clock_untrusted,Phase::clock_evaluation)};
    if(options.expired()) return {{},failure(Category::expired,Phase::clock_evaluation)};
    // Only the monotonic deadline follows: no caller code runs after expiry.
    if(std::chrono::steady_clock::now()>=transactionDeadline) return {{},failure(Category::state_timeout,Phase::publication)};
    // The source is bound to the pinned temp handle and the destination name is
    // resolved against the retained directory handle.
    const std::wstring target(committedName);
    const NTSTATUS renamed=renameRelative(temp.value,dir.value,target,currentId.has_value());
    tempCleanup.boundaryEntered=true;
    if(renamed<0) {
        const auto replaceError=static_cast<std::uint32_t>(renamed);
        // Boundary entered and replacement failure: only diagnostic reopen is permitted.
        Handle diagnostic=openPath(directory/std::wstring(committedName),GENERIC_READ|FILE_READ_ATTRIBUTES|READ_CONTROL,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN);
        const auto reopenResult=diagnostic?DiagnosticReopen::opened:DiagnosticReopen::failed;
        return {{},failure(Category::state_durability_uncertain,Phase::publication,reopenResult,replaceError)};
    }
    const auto diagnosticReopen=[&]() {
        Handle diagnostic=openPath(directory/std::wstring(committedName),GENERIC_READ|FILE_READ_ATTRIBUTES|READ_CONTROL,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN);
        return diagnostic?DiagnosticReopen::opened:DiagnosticReopen::failed;
    };
    if(checkpoint(options,Boundary::after_replace)) { return {{},failure(Category::state_durability_uncertain,Phase::publication,diagnosticReopen())}; }
    // FlushFileBuffers(temp) covers file data, not the NTFS directory entry.
    // No qualified namespace durability primitive exists in this adapter.
    if(checkpoint(options,Boundary::after_durability)) { return {{},failure(Category::state_durability_uncertain,Phase::publication,diagnosticReopen())}; }
    if(checkpoint(options,Boundary::before_reopen)) return {{},failure(Category::state_durability_uncertain,Phase::publication)};
    Handle reopened=openPath(directory/std::wstring(committedName),GENERIC_READ|FILE_READ_ATTRIBUTES|READ_CONTROL,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN);
    if(!reopened||!noReparse(reopened.value,false)||!singleLink(reopened.value)||!exactAcl(reopened.value)) return {{},failure(Category::state_durability_uncertain,Phase::publication)};
    auto reopenedId=identity(reopened.value);
    if(!reopenedId||!sameId(*tempId,*reopenedId)) return {{},failure(Category::state_durability_uncertain,Phase::publication)};
    FILE_STANDARD_INFO sizeInfo{};
    if(!GetFileInformationByHandleEx(reopened.value,FileStandardInfo,&sizeInfo,sizeof(sizeInfo))||sizeInfo.EndOfFile.QuadPart<0||static_cast<std::uint64_t>(sizeInfo.EndOfFile.QuadPart)!=intended.size()) return {{},failure(Category::state_durability_uncertain,Phase::publication)};
    std::vector<std::uint8_t> actual(intended.size()); DWORD got{};
    LARGE_INTEGER zero{}; LARGE_INTEGER position{};
    if(!SetFilePointerEx(reopened.value,zero,&position,FILE_BEGIN)||(!actual.empty()&&(!ReadFile(reopened.value,actual.data(),static_cast<DWORD>(actual.size()),&got,nullptr)||got!=actual.size()))||actual!=intended)
        return {{},failure(Category::state_durability_uncertain,Phase::publication)};
    if(checkpoint(options,Boundary::after_reopen)) return {{},failure(Category::state_durability_uncertain,Phase::publication)};
    if(!options.clockTrusted()||options.expired()) return {{},failure(Category::state_durability_uncertain,Phase::publication)};
    return {{},failure(Category::state_durability_uncertain,Phase::publication)};
}

Result<Loaded> Load(const std::filesystem::path& directory,const LoadOptions& options) {
    const auto start=std::chrono::steady_clock::now();
    const auto deadline=(std::min)(options.deadline,start+std::chrono::seconds(2));
    const auto& clock=options.clock;
    if(clock.earliest<1||clock.latest<=clock.earliest||clock.maxRegression<0||
       clock.latest>INT64_MAX||clock.maxRegression>=clock.latest-clock.earliest)
        return {{},failure(Category::clock_untrusted,Phase::request_validation)};
    if(directory.empty()||!options.cancelled||!options.trustedNowUnixNano)
        return {{},failure(Category::invalid_input,Phase::request_validation)};
    if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    const DWORD directoryAttributes=GetFileAttributesW(directory.c_str());
    if(directoryAttributes==INVALID_FILE_ATTRIBUTES) {
        const DWORD error=GetLastError();
        if(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND) return {{},failure(Category::state_missing,Phase::locked_read)};
    }
    if(!localNtfs(directory)) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    Handle dir=openPath(directory,FILE_LIST_DIRECTORY|FILE_TRAVERSE|FILE_READ_ATTRIBUTES|READ_CONTROL|SYNCHRONIZE,
        FILE_SHARE_READ|FILE_SHARE_WRITE,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT);
    if(!dir||!noReparse(dir.value,true)||!directoryPathMatchesHandle(directory,dir.value)||!exactAcl(dir.value))
        return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    const auto pinnedDirectory=identity(dir.value);
    if(!pinnedDirectory) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    constexpr DWORD flags=FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH|FILE_FLAG_OVERLAPPED;
    Handle lock=createProtected(directory/L"state-v1.lock",GENERIC_READ|GENERIC_WRITE|READ_CONTROL,
        FILE_SHARE_READ|FILE_SHARE_WRITE,flags);
    if(!lock) {
        const DWORD e=GetLastError();
        if(e!=ERROR_FILE_EXISTS&&e!=ERROR_ALREADY_EXISTS) return {{},failure(Category::state_io,Phase::locked_read,DiagnosticReopen::not_attempted,e)};
        lock=openPath(directory/L"state-v1.lock",GENERIC_READ|GENERIC_WRITE|READ_CONTROL,
            FILE_SHARE_READ|FILE_SHARE_WRITE,OPEN_EXISTING,flags);
        if(!lock) return {{},failure(Category::state_io,Phase::locked_read,DiagnosticReopen::not_attempted,GetLastError())};
    }
    if(!noReparse(lock.value,false)||!singleLink(lock.value)||!exactAcl(lock.value))
        return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    OVERLAPPED ov{};
    for(;;) {
        if(LockFileEx(lock.value,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&ov)) break;
        if(GetLastError()!=ERROR_LOCK_VIOLATION) return {{},failure(Category::state_io,Phase::locked_read,DiagnosticReopen::not_attempted,GetLastError())};
        if(options.cancelled()||std::chrono::steady_clock::now()>=deadline) return {{},failure(Category::state_timeout,Phase::locked_read)};
        Sleep(5);
    }
    struct Unlock final { HANDLE h; OVERLAPPED* o; ~Unlock(){UnlockFileEx(h,0,1,0,o);} } unlock{lock.value,&ov};
    if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
#ifdef MOTCHI_STORE_TESTING
    if(options.afterLockAcquired) options.afterLockAcquired();
#endif
    if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    const auto currentDirectory=identity(dir.value);
    if(!currentDirectory||!sameId(*pinnedDirectory,*currentDirectory)||!directoryPathMatchesHandle(directory,dir.value))
        return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    const auto readFile=[&](const wchar_t* name,std::size_t limit,std::vector<std::uint8_t>& out,Handle& file,std::optional<Identity>& fileId)->int {
        if(deadlinePassed(options,deadline)) return -3;
        file=openPath(directory/name,GENERIC_READ|FILE_READ_ATTRIBUTES|READ_CONTROL,
            FILE_SHARE_READ|FILE_SHARE_DELETE,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN);
        if(!file) { const DWORD e=GetLastError(); return e==ERROR_FILE_NOT_FOUND||e==ERROR_PATH_NOT_FOUND?0:-4; }
        if(!noReparse(file.value,false)||!singleLink(file.value)||!exactAcl(file.value)) return -1;
        fileId=identity(file.value); if(!fileId) return -4;
        FILE_STANDARD_INFO info{};
        if(!GetFileInformationByHandleEx(file.value,FileStandardInfo,&info,sizeof(info))) return -4;
        if(info.EndOfFile.QuadPart<0) return -1;
        if(static_cast<std::uint64_t>(info.EndOfFile.QuadPart)>limit) return -2;
        out.resize(static_cast<std::size_t>(info.EndOfFile.QuadPart));
        DWORD got{};
        if(!out.empty()&&(!ReadFile(file.value,out.data(),static_cast<DWORD>(out.size()),&got,nullptr)||got!=out.size())) return -4;
        return 1;
    };
    std::vector<std::uint8_t> marker,record; Handle markerHandle,recordHandle;
    std::optional<Identity> markerId,recordId;
    const int markerStatus=readFile(L"enrollment-v1.json",codec::kMaxMarkerBytes,marker,markerHandle,markerId);
    if(markerStatus==-3) return {{},failure(Category::state_timeout,Phase::locked_read)};
    if(markerStatus==-4) return {{},failure(Category::state_io,Phase::locked_read)};
    if(markerStatus==-1||markerStatus==-2) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(markerStatus==1) {
        const auto parsedMarker=codec::ParseEnrollmentMarker(marker);
        if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
        if(!parsedMarker.value) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    }
#ifdef MOTCHI_STORE_TESTING
    if(options.afterMarkerRead) options.afterMarkerRead();
#endif
    if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    const int recordStatus=readFile(L"state-v1.json",codec::kMaxRecordBytes,record,recordHandle,recordId);
    if(recordStatus==-3||deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    if(recordStatus==-4) return {{},failure(Category::state_io,Phase::locked_read)};
    if(recordStatus==-1||recordStatus==-2) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(markerStatus==0&&recordStatus==0) return {{},failure(Category::state_missing,Phase::locked_read)};
    if(markerStatus==0&&recordStatus==1) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(markerStatus==1&&recordStatus==0) return {{},failure(Category::state_missing,Phase::locked_read)};
    auto validated=codec::LoadState(marker,record,options.clock,options.requestedEnvironment,options.authenticatedRootChain);
#ifdef MOTCHI_STORE_TESTING
    if(options.afterDecode) options.afterDecode();
#endif
    if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    if(!validated.value) {
        const auto& f=*validated.failure;
        const Category c=f.category=="STATE_BINDING"?Category::state_binding:
            f.category=="CLOCK_UNTRUSTED"?Category::clock_untrusted:Category::state_corrupt;
        const Phase p=f.stage=="OPERATION_BINDING"?Phase::operation_binding:
            f.stage=="REQUEST_VALIDATION"?Phase::request_validation:Phase::secure_open_read_decode_validate;
        return {{},failure(c,p)};
    }
    if(std::holds_alternative<codec::RotateRootOnly>(validated.value->restriction))
        return {{},failure(Category::state_binding,Phase::operation_binding)};
    const auto liveNow=options.trustedNowUnixNano();
    if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    if(!liveNow||*liveNow<clock.earliest||*liveNow>clock.latest) return {{},failure(Category::clock_untrusted,Phase::clock_evaluation)};
    const auto persisted=validated.value->record["lastTrustedUnixNano"].get<std::int64_t>();
    if(*liveNow<persisted&&persisted-*liveNow>clock.maxRegression) return {{},failure(Category::clock_untrusted,Phase::clock_evaluation)};
    const auto effectiveNow=(std::max)(*liveNow,persisted);
    for(const auto& [channel,entry]:validated.value->record["applicability"].items()) {
        (void)channel;
        const auto expiry=expiryUnixSeconds(entry["applicabilityExpiresAt"].get<std::string>());
        if(!expiry) return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
        // effectiveNow is positive, so this equals expiry*1e9 <= effectiveNow without overflow.
        if(*expiry<=effectiveNow/1000000000) return {{},failure(Category::expired,Phase::clock_evaluation)};
    }
    const auto recheckName=[&](const wchar_t* name,const std::optional<Identity>& expected)->bool {
        Handle check=openPath(directory/name,FILE_READ_ATTRIBUTES|READ_CONTROL,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT);
        if(!expected) {
            if(check) return false;
            const DWORD e=GetLastError(); return e==ERROR_FILE_NOT_FOUND||e==ERROR_PATH_NOT_FOUND;
        }
        const auto actual=check?identity(check.value):std::nullopt;
        return check&&actual&&sameId(*expected,*actual)&&noReparse(check.value,false)&&singleLink(check.value)&&exactAcl(check.value);
    };
    // The cancellation callback is caller code: it runs before the final identity checks, and only
    // the monotonic deadline is read after them.
    if(deadlinePassed(options,deadline)) return {{},failure(Category::state_timeout,Phase::locked_read)};
    const auto finalDirectory=identity(dir.value);
    if(!finalDirectory||!sameId(*pinnedDirectory,*finalDirectory)||!directoryPathMatchesHandle(directory,dir.value)||
       !recheckName(L"enrollment-v1.json",markerId)||!recheckName(L"state-v1.json",recordId))
        return {{},failure(Category::state_corrupt,Phase::secure_open_read_decode_validate)};
    if(std::chrono::steady_clock::now()>=deadline) return {{},failure(Category::state_timeout,Phase::locked_read)};
    return {Loaded{std::move(*validated.value)}, {}};
}
} // namespace motchi::native_tuf::store
