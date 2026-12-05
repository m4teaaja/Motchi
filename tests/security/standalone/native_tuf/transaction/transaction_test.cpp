#include "store.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>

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
LoadOptions options() { return {std::chrono::steady_clock::now()+std::chrono::seconds(2),[]{return false;},{1790000000000000000LL,1800000000000000000LL,1000000000LL},"test",{{1,std::string(64,'a'),2829}}}; }
bool failure(const Result<Loaded>& r,Category c) { return !r.value&&r.failure&&r.failure->category==c; }
std::filesystem::path caseDir(const std::filesystem::path& root,unsigned id) { return root/(L"case-"+std::to_wstring(id)); }
bool writePair(const std::filesystem::path& d,const std::vector<std::uint8_t>& m,const std::vector<std::uint8_t>& r) {
    return protectedDirectory(d)&&protectedFile(d/L"enrollment-v1.json",m)&&protectedFile(d/L"state-v1.json",r);
}
bool expect(const std::filesystem::path& d,const LoadOptions& o,Category c) { return failure(Load(d,o),c); }
std::map<std::wstring,std::vector<std::uint8_t>> snapshot(const std::filesystem::path& d) {
    std::map<std::wstring,std::vector<std::uint8_t>> out;
    for(const auto& e:std::filesystem::directory_iterator(d)) if(e.is_regular_file()) out.emplace(e.path().filename().wstring(),read(e.path()));
    return out;
}
}
int main() {
    unsigned id=0; auto root=std::filesystem::current_path()/L"out"/L"native-tuf-transaction"/std::to_wstring(GetCurrentProcessId());
    const auto dir=caseDir(root,++id);
    if(!protectedDirectory(dir)) { std::cout<<"BLOCKED: protected directory ACL setup\n"; return 2; }
    if(!expect(dir,options(),Category::state_missing)) { std::cerr<<"empty store did not return STATE_MISSING\n"; return 1; }
    const auto marker=read(fixtures/L"enrollment"/L"valid"/L"marker.json"), record=read(fixtures/L"valid"/L"minimal.json");
    const auto markerOnly=caseDir(root,++id); if(!protectedDirectory(markerOnly)||!protectedFile(markerOnly/L"enrollment-v1.json",marker)||!expect(markerOnly,options(),Category::state_missing)) { std::cerr<<"marker without record classification failed\n"; return 1; }
    const auto recordOnly=caseDir(root,++id); if(!protectedDirectory(recordOnly)||!protectedFile(recordOnly/L"state-v1.json",record)||!expect(recordOnly,options(),Category::state_corrupt)) { std::cerr<<"record without marker classification failed\n"; return 1; }
    if(!protectedFile(dir/L"enrollment-v1.json",marker)||!protectedFile(dir/L"state-v1.json",record)) { std::cerr<<"fixture setup failed\n"; return 2; }
    const auto before=snapshot(dir);
    const auto loaded=Load(dir,options());
    if(!loaded.value||loaded.failure||snapshot(dir)!=before) { std::cerr<<"valid load failed or changed any persisted file bytes\n"; return 1; }
    auto wrong=options(); wrong.requestedEnvironment="staging";
    if(!failure(Load(dir,wrong),Category::state_binding)) { std::cerr<<"wrong environment was not STATE_BINDING\n"; return 1; }
    const auto wrongCurrentRoot=caseDir(root,++id);
    if(!writePair(wrongCurrentRoot,marker,read(fixtures/L"invalid"/L"wrong_root--binding.json"))||!expect(wrongCurrentRoot,options(),Category::state_binding)) { std::cerr<<"wrong current record root was not STATE_BINDING\n"; return 1; }
    auto wrongRoot=options(); wrongRoot.authenticatedRootChain.front().length++;
    if(!failure(Load(dir,wrongRoot),Category::state_binding)) { std::cerr<<"wrong current/initial root binding was not STATE_BINDING\n"; return 1; }
    const auto corrupt=caseDir(root,++id); if(!writePair(corrupt,marker,{'{'} )||!expect(corrupt,options(),Category::state_corrupt)) { std::cerr<<"corrupt/truncated input was accepted\n"; return 1; }
    const auto malformed=caseDir(root,++id); if(!writePair(malformed,marker,{'x','x','x'})||!expect(malformed,options(),Category::state_corrupt)) { std::cerr<<"corrupt input was accepted\n"; return 1; }
    const auto oversizedRecord=caseDir(root,++id); if(!writePair(oversizedRecord,marker,std::vector<std::uint8_t>(65537,' '))||!expect(oversizedRecord,options(),Category::state_corrupt)) { std::cerr<<"oversized record was accepted\n"; return 1; }
    const auto oversizedMarker=caseDir(root,++id); if(!protectedDirectory(oversizedMarker)||!protectedFile(oversizedMarker/L"enrollment-v1.json",std::vector<std::uint8_t>(513,' '))||!protectedFile(oversizedMarker/L"state-v1.json",record)||!expect(oversizedMarker,options(),Category::state_corrupt)) { std::cerr<<"oversized marker was accepted\n"; return 1; }
    const auto invalidClock=caseDir(root,++id); if(!protectedDirectory(invalidClock)) return 2; auto badClock=options(); badClock.clock.latest=0;
    const auto invalidClockResult=Load(invalidClock,badClock); if(!failure(invalidClockResult,Category::clock_untrusted)||invalidClockResult.failure->phase!=Phase::request_validation) { std::cerr<<"invalid clock policy was not rejected before file access\n"; return 1; }
    const auto cancelled=caseDir(root,++id); if(!protectedDirectory(cancelled)) return 2; auto cancelOptions=options(); cancelOptions.cancelled=[]{return true;};
    if(!failure(Load(cancelled,cancelOptions),Category::state_timeout)) { std::cerr<<"cancellation was not STATE_TIMEOUT\n"; return 1; }
    const auto contended=caseDir(root,++id); if(!protectedDirectory(contended)||!protectedFile(contended/L"state-v1.lock",{})) { std::cout<<"BLOCKED: lock contention fixture setup\n"; return 2; }
    HANDLE held=CreateFileW((contended/L"state-v1.lock").c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
    if(held==INVALID_HANDLE_VALUE) { std::cout<<"BLOCKED: lock open fixture\n"; return 2; }
    OVERLAPPED ov{}; if(!LockFileEx(held,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&ov)) { CloseHandle(held); std::cout<<"BLOCKED: lock contention fixture\n"; return 2; }
    auto timed=options(); timed.deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(60);
    const bool contentionOk=failure(Load(contended,timed),Category::state_timeout); UnlockFileEx(held,0,1,0,&ov); CloseHandle(held);
    if(!contentionOk) { std::cerr<<"lock deadline was not STATE_TIMEOUT\n"; return 1; }
    const auto acl=caseDir(root,++id); if(!writePair(acl,marker,record)) return 2;
    if(SetNamedSecurityInfoW(const_cast<LPWSTR>((acl/L"state-v1.json").c_str()),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,nullptr,nullptr)==ERROR_SUCCESS) {
        if(!expect(acl,options(),Category::state_corrupt)) { std::cerr<<"invalid ACL was accepted\n"; return 1; }
    } else std::cout<<"BLOCKED: host refused ACL mutation fixture\n";
    const auto link=caseDir(root,++id); if(!protectedDirectory(link)) return 2; const auto linkTarget=link/L"target"; if(!protectedFile(linkTarget,record)) return 2;
    if(!CreateSymbolicLinkW((link/L"state-v1.json").c_str(),linkTarget.c_str(),SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) std::cout<<"BLOCKED: host refused reparse fixture\n";
    else { if(!protectedFile(link/L"enrollment-v1.json",marker)||!expect(link,options(),Category::state_corrupt)) { std::cerr<<"reparse file was accepted\n"; return 1; } }
    std::filesystem::remove_all(root);
    std::cout<<"native startup load transaction PASS; reparse fixture BLOCKED by host policy where applicable\n";
    return 0;
}
