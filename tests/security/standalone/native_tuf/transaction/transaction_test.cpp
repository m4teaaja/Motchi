#include "../store/store.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <array>
#include <condition_variable>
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
int main() {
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
    std::filesystem::remove_all(root);
    std::cout<<"native startup load transaction PASS; reparse fixture BLOCKED by host policy where applicable\n";
    return 0;
}
