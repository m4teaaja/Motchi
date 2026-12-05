#include "codec.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <map>
#include <vector>

using namespace motchi::native_tuf::codec;
namespace fs = std::filesystem;
namespace {
const fs::path fixtures = fs::path(__FILE__).parent_path() / "../../../../../contracts/artifact/fixtures/standalone-qa-state-v1";
const ClockPolicy clock{1790000000000000000LL,1800000000000000000LL,1000000000LL};
const Identity root1{1,std::string(64,'a'),2829};
const Identity root2{2,std::string(64,'b'),3000};
const std::vector<Identity> chain1{root1};
std::vector<std::uint8_t> read(const fs::path& p){std::ifstream f(p,std::ios::binary);return {std::istreambuf_iterator<char>(f),{}};}
void require(bool ok,const std::string& msg){if(!ok)throw std::runtime_error(msg);}
void expectFailure(const Result<Json>& r,std::string_view cat,std::string_view stage,const std::string& name){require(!r.value&&r.failure.has_value(),name+" accepted");require(r.failure->category==cat&&r.failure->stage==stage,name+" wrong typed outcome: "+std::string(r.failure->category)+" / "+std::string(r.failure->stage));}
void expectFailure(const Result<LoadedState>& r,std::string_view cat,std::string_view stage,const std::string& name){require(!r.value&&r.failure.has_value(),name+" accepted");require(r.failure->category==cat&&r.failure->stage==stage,name+" wrong typed outcome: "+std::string(r.failure->category)+" / "+std::string(r.failure->stage));}
void expectFailure(const Result<std::vector<std::uint8_t>>& r,std::string_view cat,std::string_view stage,const std::string& name){require(!r.value&&r.failure.has_value(),name+" accepted");require(r.failure->category==cat&&r.failure->stage==stage,name+" wrong typed outcome");}
void expectDiagnostic(const Result<LoadedState>& r,std::string_view diagnostic,const std::string& name){require(!r.value&&r.failure.has_value(),name+" accepted");require(DiagnosticForTest(*r.failure)==diagnostic,name+" missed early check; diagnostic="+std::string(DiagnosticForTest(*r.failure)));}
void expectDiagnostic(const Result<std::vector<std::uint8_t>>& r,std::string_view diagnostic,const std::string& name){require(!r.value&&r.failure.has_value(),name+" accepted");require(DiagnosticForTest(*r.failure)==diagnostic,name+" missed early check; diagnostic="+std::string(DiagnosticForTest(*r.failure)));}
std::set<std::string> files(const fs::path& dir){std::set<std::string> out;for(const auto& e:fs::directory_iterator(dir))if(e.is_regular_file()&&e.path().extension()==".json")out.insert(e.path().filename().string());return out;}
void run(){
    const std::set<std::string> validNames{"minimal.json","populated.json"};
    const std::set<std::string> invalidNames{"duplicate_key--schema.json","inconsistent_relationship--ordinal.json","noncanonical--whitespace.json","unknown_field--schema.json","wrong_environment--binding.json","wrong_root--binding.json","wrong_type--environment.json","wrong_version--schema.json"};
    const std::set<std::string> markerValidNames{"marker.json"};
    const std::set<std::string> markerInvalidNames{"duplicate_key.json","missing_field.json","noncanonical.json","oversized.json","root_length_out_of_bound.json","trailing_newline.json","unknown_key.json","wrong_environment.json","wrong_type.json"};
    require(files(fixtures/"valid")==validNames,"record valid fixture set/count drift");
    require(files(fixtures/"invalid")==invalidNames,"record invalid fixture set/count drift");
    require(files(fixtures/"enrollment"/"valid")==markerValidNames,"enrollment valid fixture set/count drift");
    require(files(fixtures/"enrollment"/"invalid")==markerInvalidNames,"enrollment invalid fixture set/count drift");
    auto markerBytes=read(fixtures/"enrollment"/"valid"/"marker.json");
    for(const auto& name:validNames){auto raw=read(fixtures/"valid"/name);auto parsed=LoadState(markerBytes,raw,clock,"test",chain1);require(parsed.value.has_value(),name+" rejected");require(std::holds_alternative<NormalOperations>(parsed.value->restriction),"chain-head record must load unrestricted");auto encoded=SerializeRecord(parsed.value->record,clock);require(encoded.value.has_value()&&*encoded.value==raw,name+" did not round-trip byte-exactly");}
    const std::map<std::string,std::pair<std::string,std::string>> recordExpected{
        {"duplicate_key--schema.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"inconsistent_relationship--ordinal.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"noncanonical--whitespace.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"unknown_field--schema.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"wrong_environment--binding.json",{"STATE_BINDING","OPERATION_BINDING"}},
        {"wrong_root--binding.json",{"STATE_BINDING","OPERATION_BINDING"}},
        {"wrong_type--environment.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"wrong_version--schema.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}}};
    for(const auto& [name,want]:recordExpected)expectFailure(LoadState(markerBytes,read(fixtures/"invalid"/name),clock,"test",chain1),want.first,want.second,name);
    auto duplicateRecord=LoadState(markerBytes,read(fixtures/"invalid"/"duplicate_key--schema.json"),clock,"test",chain1);expectDiagnostic(duplicateRecord,"duplicate","duplicate member must be rejected by SAX before JSON map construction");
    auto duplicateMarker=ParseEnrollmentMarker(read(fixtures/"enrollment"/"invalid"/"duplicate_key.json"));require(!duplicateMarker.value&&duplicateMarker.failure&&DiagnosticForTest(*duplicateMarker.failure)=="duplicate","marker duplicate must hit duplicate-key check");
    auto invalidPolicy=clock;invalidPolicy.latest=invalidPolicy.earliest;expectFailure(LoadState({}, {},invalidPolicy,"test",chain1),"CLOCK_UNTRUSTED","REQUEST_VALIDATION","invalid clock policy");
    auto exact=read(fixtures/"valid"/"minimal.json");exact.resize(kMaxRecordBytes,' ');expectFailure(LoadState(markerBytes,exact,clock,"test",chain1),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","at record limit but noncanonical");exact.push_back(' ');auto oversizedRecord=LoadState(markerBytes,exact,clock,"test",chain1);expectFailure(oversizedRecord,"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","record limit plus one");expectDiagnostic(oversizedRecord,"size","record limit plus one must be checked before parsing");
    for(const auto& name:markerValidNames){auto raw=read(fixtures/"enrollment"/"valid"/name);auto parsed=ParseEnrollmentMarker(raw);require(parsed.value.has_value(),name+" rejected");auto encoded=SerializeEnrollmentMarker(*parsed.value);require(encoded.value.has_value()&&*encoded.value==raw&&raw.back()!='\n',name+" marker must round-trip without terminal LF");}
    for(const auto& name:markerInvalidNames)expectFailure(ParseEnrollmentMarker(read(fixtures/"enrollment"/"invalid"/name)),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE",name);
    auto marker=read(fixtures/"enrollment"/"valid"/"marker.json");marker.resize(kMaxMarkerBytes,' ');expectFailure(ParseEnrollmentMarker(marker),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","marker limit");marker.push_back(' ');expectFailure(ParseEnrollmentMarker(marker),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","marker limit plus one");
    const std::vector<std::uint8_t> malformed{0xff};expectFailure(LoadState(markerBytes,malformed,clock,"test",chain1),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","invalid UTF-8");
    auto minimal=read(fixtures/"valid"/"minimal.json");auto asString=[](const std::vector<std::uint8_t>& v){return std::string(v.begin(),v.end());};
    auto withBytes=[&](std::string value){return std::vector<std::uint8_t>(value.begin(),value.end());};
    auto base=asString(minimal);const std::string timeToken="1795953600000000000";
    for(const auto& [label,token]:std::map<std::string,std::string>{{"fraction","1.0"},{"exponent","1e0"},{"plus","+1"},{"leading zero","01"},{"negative zero","-0"}}){auto input=base;const auto at=input.find(timeToken);require(at!=std::string::npos,"fixture time token missing");input.replace(at,timeToken.size(),token);expectFailure(LoadState(markerBytes,withBytes(input),clock,"test",chain1),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE",label);}
    auto bom=std::vector<std::uint8_t>{0xef,0xbb,0xbf};bom.insert(bom.end(),minimal.begin(),minimal.end());expectFailure(LoadState(markerBytes,bom,clock,"test",chain1),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","BOM");
    auto trailing=minimal;trailing.push_back(' ');expectFailure(LoadState(markerBytes,trailing,clock,"test",chain1),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","trailing data");
    auto nonAscii=base;const auto env=nonAscii.find("\"environment\":\"test\"");require(env!=std::string::npos,"fixture environment missing");nonAscii.replace(env,std::string("\"environment\":\"test\"").size(),"\"environment\":\"t\xc3\xa9st\"");expectFailure(LoadState(markerBytes,withBytes(nonAscii),clock,"test",chain1),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","non-ASCII persisted string");
    auto deep=LoadState(markerBytes,withBytes("[[[[[[[[[0]]]]]]]]]"),clock,"test",chain1);expectFailure(deep,"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","excessive nesting");expectDiagnostic(deep,"depth","nesting depth must be checked during SAX traversal");

    const ClockPolicy wideClock{1,std::numeric_limits<std::int64_t>::max(),0};
    auto wide = Json::parse(base);
    wide["lastTrustedUnixNano"] = std::numeric_limits<std::int64_t>::max();
    wide["schema"] = 1;
    wide["accepted"] = Json::object();
    wide["applicability"] = Json::object();
    auto wideBytes = withBytes(wide.dump());
    require(LoadState(markerBytes,wideBytes,wideClock,"test",chain1).value.has_value(),"INT64_MAX with {1,INT64_MAX,0} rejected");
    auto plusOne = base;const auto maxAt=plusOne.find(timeToken);require(maxAt!=std::string::npos,"time token missing for int64 overflow vector");plusOne.replace(maxAt,timeToken.size(),"9223372036854775808");expectFailure(LoadState(markerBytes,withBytes(plusOne),wideClock,"test",chain1),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","INT64_MAX plus one");
    auto schemaFloat = base;const auto schemaAt=schemaFloat.find("\"schema\":1");require(schemaAt!=std::string::npos,"schema token missing");schemaFloat.replace(schemaAt,std::string("\"schema\":1").size(),"\"schema\":1.0");expectFailure(LoadState(markerBytes,withBytes(schemaFloat),clock,"test",chain1),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","schema 1.0 must not equal integer schema 1");

    auto populated=Json::parse(asString(read(fixtures/"valid"/"populated.json")));
    auto acceptedLow=populated;acceptedLow["accepted"]["dev"]["acceptedAtUnixNano"]=clock.earliest-1;expectFailure(SerializeRecord(acceptedLow,clock),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","accepted-time lower bound");
    auto incomparable=populated;incomparable["accepted"]["stable"]=incomparable["accepted"]["dev"];incomparable["accepted"]["stable"]["channel"]="stable";incomparable["accepted"]["stable"]["roles"]["timestamp"]["version"]=6;incomparable["accepted"]["stable"]["roles"]["snapshot"]["version"]=2;expectFailure(SerializeRecord(incomparable,clock),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","shared floors must be comparable");
    auto ordinalTarget=populated;ordinalTarget["applicability"]["dev"]["target"]["length"]=ordinalTarget["applicability"]["dev"]["target"]["length"].get<std::int64_t>()+1;expectFailure(SerializeRecord(ordinalTarget,clock),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","equal-ordinal target identity");
    auto ordinalChannelRole=populated;ordinalChannelRole["applicability"]["dev"]["channelRole"]["version"]=3;expectFailure(SerializeRecord(ordinalChannelRole,clock),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","equal-ordinal channel-role identity");
    auto trailingHyphen=populated;const auto originalName=trailingHyphen["accepted"]["dev"]["target"]["name"].get<std::string>();auto hyphenName=originalName.substr(0,originalName.size()-3)+"x-";trailingHyphen["accepted"]["dev"]["target"]["name"]=hyphenName;trailingHyphen["applicability"]["dev"]["target"]["name"]=hyphenName;trailingHyphen["applicability"]["dev"]["assignmentTarget"]["name"]="dev/"+hyphenName+".assignment.json";expectFailure(SerializeRecord(trailingHyphen,clock),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","target suffix trailing hyphen is rejected per schema");
    Json deeplyNested=Json::array();auto* nested=&deeplyNested;for(unsigned i=0;i<kMaxJsonDepth+1;++i){nested->push_back(Json::array());nested=&nested->back();}*nested=0;expectDiagnostic(SerializeRecord(deeplyNested,clock),"shape-depth","serializer must bound depth before recursive traversal");

    auto markerMismatch=markerBytes;const std::string anchorDigest(64,'a');const auto anchorAt=std::search(markerMismatch.begin(),markerMismatch.end(),anchorDigest.begin(),anchorDigest.end());
    require(anchorAt!=markerMismatch.end(),"marker anchor digest not found");std::fill(anchorAt,anchorAt+64,'c');auto anchorFailure=LoadState(markerMismatch,minimal,clock,"test",chain1);expectFailure(anchorFailure,"STATE_BINDING","OPERATION_BINDING","marker anchor mismatch");expectDiagnostic(anchorFailure,"binding","anchor mismatch must fail binding");
    expectFailure(LoadState(markerBytes,read(fixtures/"valid"/"populated.json"),clock,"test",{}),"STATE_BINDING","OPERATION_BINDING","empty authenticated root chain");
    expectFailure(LoadState(markerBytes,read(fixtures/"valid"/"populated.json"),clock,"test",{root2}),"STATE_BINDING","OPERATION_BINDING","chain origin differs from marker anchor");
    auto corruptWithoutOrigin=populated;corruptWithoutOrigin["accepted"]["dev"]["promotionOrdinal"]=0;expectFailure(LoadState(markerBytes,withBytes(corruptWithoutOrigin.dump()),clock,"test",{}),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","intrinsic record corruption precedes unavailable chain origin");
    auto wrongEnvironment=LoadState(markerBytes,minimal,clock,"staging",chain1);expectFailure(wrongEnvironment,"STATE_BINDING","OPERATION_BINDING","requested environment mismatch");
    auto foreignCurrent=Json::parse(base);foreignCurrent["root"]["version"]=3;foreignCurrent["root"]["sha256"]=std::string(64,'c');auto missingRoot=LoadState(markerBytes,withBytes(foreignCurrent.dump()),clock,"test",{root1,root2});expectFailure(missingRoot,"STATE_BINDING","OPERATION_BINDING","record root absent from chain");
    auto lagging=LoadState(markerBytes,minimal,clock,"test",{root1,root2});require(lagging.value.has_value(),"one-behind root should load with recovery restriction");require(std::holds_alternative<RotateRootOnly>(lagging.value->restriction),"one-behind record must not return unrestricted operations");const auto& recovery=std::get<RotateRootOnly>(lagging.value->restriction);require(recovery.immediateSuccessor.version==root2.version&&recovery.immediateSuccessor.sha256==root2.sha256&&recovery.immediateSuccessor.length==root2.length,"one-behind load did not force exactly the immediate RotateRoot successor");
    auto headRecord=Json::parse(base);headRecord["root"]["version"]=root2.version;headRecord["root"]["sha256"]=root2.sha256;headRecord["root"]["length"]=root2.length;auto headBytes=withBytes(headRecord.dump());auto headRestart=LoadState(markerBytes,headBytes,clock,"test",{root1,root2});require(headRestart.value&&std::holds_alternative<NormalOperations>(headRestart.value->restriction),"chain-head restart must be unrestricted");

    auto corruptForeign=Json::parse(asString(read(fixtures/"valid"/"populated.json")));corruptForeign["environment"]="staging";corruptForeign["root"]["version"]=2;corruptForeign["root"]["sha256"]=root2.sha256;corruptForeign["root"]["length"]=root2.length;corruptForeign["accepted"]["dev"]["roles"]["root"]["sha256"]=std::string(64,'c');auto foreignFailure=LoadState(markerBytes,withBytes(corruptForeign.dump()),clock,"production",{root1,root2});expectFailure(foreignFailure,"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","foreign historical root precedes environment and current-root binding");
}
}
int main(){try{run();std::cout<<"native state codec corpus PASS\n";return 0;}catch(const std::exception& e){std::cerr<<"native state codec corpus FAIL: "<<e.what()<<'\n';return 1;}}
