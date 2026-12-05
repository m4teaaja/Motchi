#include "store.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>

#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using namespace motchi::native_tuf::store;

namespace {
bool protectedDirectory(const std::filesystem::path& path) {
    std::filesystem::create_directories(path);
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
std::filesystem::path newDirectory(unsigned id) {
    return std::filesystem::current_path()/L"out"/L"native-tuf-store"/L"store-tests"/(L"case-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(id));
}
PublishOptions optionsFor(std::function<bool(Boundary)> inject={}) {
    return {std::chrono::steady_clock::now()+std::chrono::seconds(2),[]{return false;},[]{return true;},[]{return false;},std::move(inject)};
}
bool expectedFailure(const Result<Published>& result,Category category) {
    return result.failure && result.failure->category==category && !result.value;
}
}

int main() {
    const auto now=std::chrono::steady_clock::now();
    PublishOptions options{now+std::chrono::seconds(2),[]{return false;},[]{return true;},[]{return false;},{}};
    const auto invalid=Publish({},L"state-v1.json",{1},options);
    if(!invalid.failure || invalid.failure->category!=Category::invalid_input || invalid.failure->phase!=Phase::request_validation) {
        std::cerr<<"invalid request did not map to INVALID_INPUT / REQUEST_VALIDATION\n"; return 1;
    }
    const auto badName=Publish(std::filesystem::path(L"."),L"other.json",{1},options);
    if(!badName.failure || badName.failure->category!=Category::invalid_input) {
        std::cerr<<"unapproved name was accepted\n"; return 1;
    }
    const auto oversized=Publish(std::filesystem::path(L"."),L"enrollment-v1.json",std::vector<std::uint8_t>(513),options);
    if(!oversized.failure || oversized.failure->category!=Category::invalid_input) {
        std::cerr<<"oversized marker was accepted\n"; return 1;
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
        {Boundary::after_reopen,Category::clock_untrusted}
    }};
    unsigned id=0;
    for(const auto& item:faults) {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected disposable directory ACL setup\n"; return 2; }
        const std::vector<std::uint8_t> bytes{'{','}'};
        bool reached=false;
        const auto result=Publish(directory,L"state-v1.json",bytes,optionsFor([&](Boundary at){if(at==item.boundary) reached=true;return at==item.boundary;}));
        if(!reached) { std::cerr<<"NOT_RUN: publication boundary "<<id<<" was not reached\n"; std::filesystem::remove_all(directory); continue; }
        if(!expectedFailure(result,item.category)) { std::cerr<<"publication fault mapped to wrong result at boundary "<<id<<" expected="<<static_cast<int>(item.category)<<" actual="<<(result.failure?static_cast<int>(result.failure->category):-1)<<" phase="<<(result.failure?static_cast<int>(result.failure->phase):-1)<<"\n"; return 1; }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected disposable directory ACL setup\n"; return 2; }
        const std::vector<std::uint8_t> bytes{'{','}'};
        const auto result=Publish(directory,L"state-v1.json",bytes,optionsFor());
        if(!expectedFailure(result,Category::state_durability_uncertain)) { std::cerr<<"unqualified namespace durability was reported as success\n"; return 1; }
        std::ifstream input(directory/L"state-v1.json",std::ios::binary);
        const std::string actual((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
        if(actual!="{}") { std::cerr<<"exact reopen bytes were not published\n"; return 1; }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected disposable directory ACL setup\n"; return 2; }
        const std::vector<std::uint8_t> bytes{'{','}'};
        const auto baseline=Publish(directory,L"state-v1.json",bytes,optionsFor());
        if(!expectedFailure(baseline,Category::state_durability_uncertain)) { std::cerr<<"baseline publication did not fail closed\n"; return 1; }
        if(!CreateHardLinkW((directory/L"hardlink.json").c_str(),(directory/L"state-v1.json").c_str(),nullptr)) {
            std::cerr<<"BLOCKED: filesystem refused hard-link fixture\n";
        } else {
            const auto linked=Publish(directory,L"state-v1.json",bytes,optionsFor());
            if(!expectedFailure(linked,Category::state_corrupt)) { std::cerr<<"hard-linked committed file was accepted\n"; return 1; }
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected disposable directory ACL setup\n"; return 2; }
        const std::vector<std::uint8_t> bytes{'{','}'};
        const auto baseline=Publish(directory,L"state-v1.json",bytes,optionsFor());
        if(!expectedFailure(baseline,Category::state_durability_uncertain)) { std::cerr<<"baseline publication did not fail closed\n"; return 1; }
        const bool changed=DeleteFileW((directory/L"state-v1.json").c_str())!=FALSE &&
            static_cast<bool>(std::ofstream(directory/L"state-v1.json",std::ios::binary).write("{}",2));
        if(!changed) { std::cerr<<"BLOCKED: host prevented identity-swap fixture\n"; }
        else {
            const auto swapped=Publish(directory,L"state-v1.json",bytes,optionsFor());
            if(!expectedFailure(swapped,Category::state_corrupt)) { std::cerr<<"committed-name identity swap was accepted\n"; return 1; }
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory=newDirectory(++id);
        if(!protectedDirectory(directory)) { std::cerr<<"BLOCKED: protected disposable directory ACL setup\n"; return 2; }
        const auto target=directory/L"link-target";
        std::ofstream(target).write("x",1);
        if(!CreateSymbolicLinkW((directory/L"state-v1.json").c_str(),target.c_str(),SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
            std::cerr<<"BLOCKED: host policy does not permit symlink fixture\n";
        } else {
            const auto linked=Publish(directory,L"state-v1.json",std::vector<std::uint8_t>{'{','}'},optionsFor());
            if(!expectedFailure(linked,Category::state_corrupt)) { std::cerr<<"reparse-point committed file was accepted\n"; return 1; }
        }
        std::filesystem::remove_all(directory);
    }
    std::cout<<"native store reachable fault corpus PASS; see NOT_RUN boundary rows above\n";
    return 0;
}
