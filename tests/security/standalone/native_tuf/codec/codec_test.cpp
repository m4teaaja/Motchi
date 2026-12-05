#include "codec.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <map>
#include <vector>

using namespace motchi::native_tuf::codec;
namespace fs = std::filesystem;
namespace {
const fs::path fixtures = fs::path(__FILE__).parent_path() / "../../../../../contracts/artifact/fixtures/standalone-qa-state-v1";
const ClockPolicy clock{1790000000000000000LL,1800000000000000000LL,1000000000LL};
const Binding binding{"test",{1,std::string(64,'a'),2829},{{1,std::string(64,'a'),2829}}};
std::vector<std::uint8_t> read(const fs::path& p){std::ifstream f(p,std::ios::binary);return {std::istreambuf_iterator<char>(f),{}};}
void require(bool ok,const std::string& msg){if(!ok)throw std::runtime_error(msg);}
void expectFailure(const Result<Json>& r,std::string_view cat,std::string_view stage,const std::string& name){require(!r.value&&r.failure.has_value(),name+" accepted");require(r.failure->category==cat&&r.failure->stage==stage,name+" wrong typed outcome: "+r.failure->category+" / "+r.failure->stage);}
void expectFailure(const Result<std::vector<std::uint8_t>>& r,std::string_view cat,std::string_view stage,const std::string& name){require(!r.value&&r.failure.has_value(),name+" accepted");require(r.failure->category==cat&&r.failure->stage==stage,name+" wrong typed outcome");}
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
    for(const auto& name:validNames){auto raw=read(fixtures/"valid"/name);auto parsed=ParseRecord(raw,clock,binding);require(parsed.value.has_value(),name+" rejected");auto encoded=SerializeRecord(*parsed.value,clock);require(encoded.value.has_value()&&*encoded.value==raw,name+" did not round-trip byte-exactly");}
    const std::map<std::string,std::pair<std::string,std::string>> recordExpected{
        {"duplicate_key--schema.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"inconsistent_relationship--ordinal.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"noncanonical--whitespace.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"unknown_field--schema.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"wrong_environment--binding.json",{"STATE_BINDING","OPERATION_BINDING"}},
        {"wrong_root--binding.json",{"STATE_BINDING","OPERATION_BINDING"}},
        {"wrong_type--environment.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}},
        {"wrong_version--schema.json",{"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE"}}};
    for(const auto& [name,want]:recordExpected)expectFailure(ParseRecord(read(fixtures/"invalid"/name),clock,binding),want.first,want.second,name);
    auto invalidPolicy=clock;invalidPolicy.latest=invalidPolicy.earliest;expectFailure(ParseRecord({},invalidPolicy,binding),"CLOCK_UNTRUSTED","REQUEST_VALIDATION","invalid clock policy");
    auto exact=read(fixtures/"valid"/"minimal.json");exact.resize(kMaxRecordBytes,' ');expectFailure(ParseRecord(exact,clock,binding),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","record limit");exact.push_back(' ');expectFailure(ParseRecord(exact,clock,binding),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","record limit plus one");
    for(const auto& name:markerValidNames){auto raw=read(fixtures/"enrollment"/"valid"/name);auto parsed=ParseEnrollmentMarker(raw);require(parsed.value.has_value(),name+" rejected");auto encoded=SerializeEnrollmentMarker(*parsed.value);require(encoded.value.has_value()&&*encoded.value==raw&&raw.back()!='\n',name+" marker must round-trip without terminal LF");}
    for(const auto& name:markerInvalidNames)expectFailure(ParseEnrollmentMarker(read(fixtures/"enrollment"/"invalid"/name)),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE",name);
    auto marker=read(fixtures/"enrollment"/"valid"/"marker.json");marker.resize(kMaxMarkerBytes,' ');expectFailure(ParseEnrollmentMarker(marker),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","marker limit");marker.push_back(' ');expectFailure(ParseEnrollmentMarker(marker),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","marker limit plus one");
    const std::vector<std::uint8_t> malformed{0xff};expectFailure(ParseRecord(malformed,clock,binding),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","invalid UTF-8");
    auto minimal=read(fixtures/"valid"/"minimal.json");auto asString=[](const std::vector<std::uint8_t>& v){return std::string(v.begin(),v.end());};
    auto withBytes=[&](std::string value){return std::vector<std::uint8_t>(value.begin(),value.end());};
    auto base=asString(minimal);const std::string timeToken="1795953600000000000";
    for(const auto& [label,token]:std::map<std::string,std::string>{{"fraction","1.0"},{"exponent","1e0"},{"plus","+1"},{"leading zero","01"},{"negative zero","-0"}}){auto input=base;const auto at=input.find(timeToken);require(at!=std::string::npos,"fixture time token missing");input.replace(at,timeToken.size(),token);expectFailure(ParseRecord(withBytes(input),clock,binding),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE",label);}
    auto bom=std::vector<std::uint8_t>{0xef,0xbb,0xbf};bom.insert(bom.end(),minimal.begin(),minimal.end());expectFailure(ParseRecord(bom,clock,binding),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","BOM");
    auto trailing=minimal;trailing.push_back(' ');expectFailure(ParseRecord(trailing,clock,binding),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","trailing data");
    auto nonAscii=base;const auto env=nonAscii.find("\"environment\":\"test\"");require(env!=std::string::npos,"fixture environment missing");nonAscii.replace(env,std::string("\"environment\":\"test\"").size(),"\"environment\":\"t\xc3\xa9st\"");expectFailure(ParseRecord(withBytes(nonAscii),clock,binding),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","non-ASCII persisted string");
    expectFailure(ParseRecord(withBytes("[[[[[[[[[0]]]]]]]]]"),clock,binding),"STATE_CORRUPT","SECURE_OPEN_READ_DECODE_VALIDATE","excessive nesting");
}
}
int main(){try{run();std::cout<<"native state codec corpus PASS\n";return 0;}catch(const std::exception& e){std::cerr<<"native state codec corpus FAIL: "<<e.what()<<'\n';return 1;}}
