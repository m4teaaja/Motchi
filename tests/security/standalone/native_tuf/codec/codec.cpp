#include "codec.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <string>

namespace motchi::native_tuf::codec {
namespace {
constexpr std::string_view kCorrupt = "STATE_CORRUPT";
constexpr std::string_view kDecode = "SECURE_OPEN_READ_DECODE_VALIDATE";
constexpr std::string_view kBinding = "OPERATION_BINDING";
Failure bad(std::string_view diagnostic = "schema") {
    Failure result{kCorrupt, kDecode};
#ifdef MOTCHI_CODEC_TESTING
    result.diagnostic = diagnostic;
#else
    (void)diagnostic;
#endif
    return result;
}
Failure bindingBad() {
    Failure result{"STATE_BINDING", kBinding};
#ifdef MOTCHI_CODEC_TESTING
    result.diagnostic = "binding";
#endif
    return result;
}

class DuplicateSax final : public nlohmann::json_sax<Json> {
public:
    bool null() override { return true; }
    bool boolean(bool) override { return true; }
    bool number_integer(number_integer_t) override { return true; }
    bool number_unsigned(number_unsigned_t) override { return true; }
    bool number_float(number_float_t, const string_t&) override { return true; }
    bool string(string_t&) override { return true; }
    bool binary(binary_t&) override { return true; }
    bool start_object(std::size_t) override { if (++depth_ > kMaxJsonDepth) { tooDeep_ = true; return false; } names_.emplace_back(); return true; }
    bool key(string_t& key) override { if (!names_.back().insert(key).second) { duplicate_ = true; return false; } return true; }
    bool end_object() override { names_.pop_back(); --depth_; return true; }
    bool start_array(std::size_t) override { if (++depth_ > kMaxJsonDepth) { tooDeep_ = true; return false; } return true; }
    bool end_array() override { --depth_; return true; }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override { return false; }
private:
    unsigned depth_{};
    std::vector<std::set<std::string>> names_;
public:
    bool duplicate_{};
    bool tooDeep_{};
};

bool ascii(std::string_view s) { return std::all_of(s.begin(), s.end(), [](unsigned char c) { return c < 0x80; }); }
bool boundedAsciiTree(const Json& root) {
    std::vector<std::pair<const Json*, unsigned>> pending{{&root, 1}};
    while (!pending.empty()) {
        const auto [value, depth] = pending.back();
        pending.pop_back();
        if (depth > kMaxJsonDepth) return false;
        if (value->is_string() && !ascii(value->get_ref<const Json::string_t&>())) return false;
        if (value->is_array()) for (const auto& child : *value) pending.emplace_back(&child, depth + 1);
        if (value->is_object()) for (auto it = value->begin(); it != value->end(); ++it) {
            if (!ascii(it.key())) return false;
            pending.emplace_back(&it.value(), depth + 1);
        }
    }
    return true;
}
bool hasOnly(const Json& j, std::initializer_list<std::string_view> names) {
    if (!j.is_object() || j.size() != names.size()) return false;
    for (auto n : names) if (!j.contains(std::string(n))) return false;
    return true;
}
bool number(const Json& j, std::int64_t lo, std::int64_t hi) {
    return j.is_number_integer() && !j.is_number_unsigned() ? (j.get<std::int64_t>() >= lo && j.get<std::int64_t>() <= hi)
        : j.is_number_unsigned() && j.get<std::uint64_t>() <= static_cast<std::uint64_t>(hi) && j.get<std::uint64_t>() >= static_cast<std::uint64_t>(lo);
}
bool digest(const Json& j) { if (!j.is_string()) return false; const auto s=j.get<std::string>(); return s.size()==64 && std::all_of(s.begin(),s.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');}); }
bool identity(const Json& j, std::int64_t maxLength) {
    return hasOnly(j,{"version","sha256","length"}) && number(j["version"],1,9007199254740991LL) && digest(j["sha256"]) && number(j["length"],1,maxLength);
}
std::string channelName(const Json& j) { return j.is_string()?j.get<std::string>():std::string{}; }
bool validTarget(const Json& j) {
    if (!hasOnly(j,{"name","sha256","length"}) || !j["name"].is_string() || !digest(j["sha256"]) || !number(j["length"],1,134217728)) return false;
    const auto n=j["name"].get<std::string>(); if(n.size()<66 || n[64]!='.') return false;
    if(!std::all_of(n.begin(),n.begin()+64,[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');})) return false;
    if(n.substr(0,64)!=j["sha256"].get<std::string>()) return false;
    const auto suffix=std::string_view(n).substr(65); if(suffix.empty()||suffix.size()>96) return false;
    if(!((suffix[0]>='a'&&suffix[0]<='z')||(suffix[0]>='0'&&suffix[0]<='9'))) return false;
    if(!((suffix.back()>='a'&&suffix.back()<='z')||(suffix.back()>='0'&&suffix.back()<='9'))) return false;
    return std::all_of(suffix.begin(),suffix.end(),[](char c){return (c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='-';});
}
bool validExpiry(const Json& j) {
    if(!j.is_string()) return false; const auto s=j.get<std::string>();
    if(s.size()!=20 || s[4]!='-'||s[7]!='-'||s[10]!='T'||s[13]!=':'||s[16]!=':'||s[19]!='Z') return false;
    for(std::size_t i=0;i<s.size();++i) if(i!=4&&i!=7&&i!=10&&i!=13&&i!=16&&i!=19&& (s[i]<'0'||s[i]>'9')) return false;
    const auto val=[&](std::size_t i,std::size_t n){int x=0;for(std::size_t k=0;k<n;++k)x=x*10+s[i+k]-'0';return x;};
    const int y=val(0,4),m=val(5,2),d=val(8,2),h=val(11,2),mi=val(14,2),sec=val(17,2);
    if(y==0||m<1||m>12||h>23||mi>59||sec>59)return false;
    const bool leap=y%4==0&&(y%100!=0||y%400==0); const int days[]={31,leap?29:28,31,30,31,30,31,31,30,31,30,31};
    return d>=1&&d<=days[m-1];
}
bool validRoleFloors(const Json& roles) {
    if(!hasOnly(roles,{"root","timestamp","snapshot","targets","channel"}))return false;
    return identity(roles["root"],512000)&&identity(roles["timestamp"],16384)&&identity(roles["snapshot"],2000000)&&identity(roles["targets"],5000000)&&identity(roles["channel"],5000000);
}
bool validAccepted(const Json& a, std::string_view key, const ClockPolicy& clock, std::int64_t last) {
    return hasOnly(a,{"target","promotionOrdinal","channel","roles","acceptedAtUnixNano"}) && validTarget(a["target"]) && number(a["promotionOrdinal"],1,9007199254740991LL) && a["channel"].is_string() && channelName(a["channel"])==key && validRoleFloors(a["roles"]) && number(a["acceptedAtUnixNano"],clock.earliest,clock.latest) && a["acceptedAtUnixNano"].get<std::int64_t>()<=last;
}
bool validAssignment(const Json& j, std::string_view channel, std::string_view target) {
    if(!hasOnly(j,{"name","sha256","length"})||!j["name"].is_string()||!digest(j["sha256"])||!number(j["length"],1,8192))return false;
    return j["name"].get<std::string>()==std::string(channel)+"/"+std::string(target)+".assignment.json";
}
bool sameIdentity(const Json& a,const Json& b){return a==b;}
bool validateRecord(const Json& j,const ClockPolicy& clock) {
    if(!hasOnly(j,{"schema","environment","root","lastTrustedUnixNano","accepted","applicability"})||!number(j["schema"],1,1)||!j["environment"].is_string()||!j["root"].is_object()||!identity(j["root"],512000)||!j["accepted"].is_object()||!j["applicability"].is_object()||!number(j["lastTrustedUnixNano"],clock.earliest,clock.latest))return false;
    const auto env=j["environment"].get<std::string>(); if(env!="local"&&env!="test"&&env!="staging"&&env!="production")return false;
    const auto last=j["lastTrustedUnixNano"].get<std::int64_t>();
    for(auto it=j["accepted"].begin();it!=j["accepted"].end();++it){const auto k=it.key(); if(k!="stable"&&k!="beta"&&k!="dev")return false; if(!validAccepted(it.value(),k,clock,last))return false;
        const auto& rr=it.value()["roles"]["root"]; auto rv=rr["version"].get<std::int64_t>(),current=j["root"]["version"].get<std::int64_t>(); if(rv>current||(rv==current&&!sameIdentity(rr,j["root"])))return false;
        for(auto jt=j["accepted"].begin();jt!=it;++jt) { bool ahead=true,behind=true; for(auto role:{"root","timestamp","snapshot","targets"}) {const auto& x=it.value()["roles"][role];const auto& y=jt.value()["roles"][role];auto xv=x["version"].get<std::int64_t>(),yv=y["version"].get<std::int64_t>(); if(xv==yv&&!sameIdentity(x,y))return false; if(xv<yv)ahead=false; if(xv>yv)behind=false;} if(!ahead&&!behind)return false; }
    }
    for(auto it=j["applicability"].begin();it!=j["applicability"].end();++it){const auto k=it.key();if(k!="stable"&&k!="beta"&&k!="dev"||!j["accepted"].contains(k))return false;const auto& a=it.value();if(!hasOnly(a,{"assignmentTarget","target","promotionOrdinal","channelRole","applicabilityExpiresAt"})||!validTarget(a["target"])||!identity(a["channelRole"],5000000)||!number(a["promotionOrdinal"],1,9007199254740991LL)||!validExpiry(a["applicabilityExpiresAt"]))return false;
        const auto& ac=j["accepted"][k];if(a["promotionOrdinal"].get<std::int64_t>()>ac["promotionOrdinal"].get<std::int64_t>()||!validAssignment(a["assignmentTarget"],k,a["target"]["name"].get<std::string>()))return false;
        if(a["promotionOrdinal"]==ac["promotionOrdinal"]&&(!sameIdentity(a["target"],ac["target"])||!sameIdentity(a["channelRole"],ac["roles"]["channel"])))return false;
        const auto& cr=a["channelRole"];const auto& ar=ac["roles"]["channel"];auto cv=cr["version"].get<std::int64_t>(),av=ar["version"].get<std::int64_t>();if(cv>av||(cv==av&&!sameIdentity(cr,ar)))return false;
    }
    return true;
}
bool validMarker(const Json& j){return hasOnly(j,{"schema","environment","initialRoot"})&&number(j["schema"],1,1)&&j["environment"]=="test"&&identity(j["initialRoot"],512000);}
std::vector<std::uint8_t> bytesOf(std::string s){return {s.begin(),s.end()};}
Result<Json> parse(const std::vector<std::uint8_t>& b,std::size_t limit){if(b.size()>limit)return {{},bad("size")};if(b.size()>=3&&b[0]==0xef&&b[1]==0xbb&&b[2]==0xbf)return {{},bad("parse")};DuplicateSax sax;if(!Json::sax_parse(b.begin(),b.end(),&sax))return {{},bad(sax.tooDeep_?"depth":sax.duplicate_?"duplicate":"parse")};Json j=Json::parse(b.begin(),b.end());return {std::move(j),{}};}
std::string canonical(const Json& j){return j.dump(-1,' ',false,Json::error_handler_t::strict);}
bool validClock(const ClockPolicy& c){return c.earliest>=1&&c.latest>c.earliest&&c.maxRegression>=0&&c.latest<=std::numeric_limits<std::int64_t>::max()&&c.maxRegression<c.latest-c.earliest;}
Identity toIdentity(const Json& j){return {j["version"].get<std::int64_t>(),j["sha256"].get<std::string>(),j["length"].get<std::int64_t>()};}
bool sameIdentity(const Identity& a,const Identity& b){return a.version==b.version&&a.sha256==b.sha256&&a.length==b.length;}
} // namespace

Result<LoadedState> LoadState(const std::vector<std::uint8_t>& markerBytes,
                              const std::vector<std::uint8_t>& recordBytes,
                              const ClockPolicy& clock,
                              std::string_view requestedEnvironment,
                              const std::vector<Identity>& authenticatedRootChain) {
    try {
        if (!validClock(clock)) return {{}, Failure{"CLOCK_UNTRUSTED", "REQUEST_VALIDATION"}};

        // Contract order: marker bytes first, then record bytes and all record relationships.
        auto marker = parse(markerBytes, kMaxMarkerBytes);
        if (!marker.value) return {{}, marker.failure};
        if (!boundedAsciiTree(*marker.value) || !validMarker(*marker.value) ||
            canonical(*marker.value) != std::string(markerBytes.begin(), markerBytes.end())) return {{}, bad()};

        auto record = parse(recordBytes, kMaxRecordBytes);
        if (!record.value) return {{}, record.failure};
        const auto& j = *record.value;
        if (!boundedAsciiTree(j) || !validateRecord(j, clock) ||
            canonical(j) != std::string(recordBytes.begin(), recordBytes.end())) return {{}, bad()};

        // The authenticated chain origin is request binding. Intrinsic record
        // validation above retains precedence when the chain is unavailable.
        if (authenticatedRootChain.empty() || !sameIdentity(toIdentity((*marker.value)["initialRoot"]), authenticatedRootChain.front()))
            return {{}, bindingBad()};

        // Once the trusted origin is established, historical accepted roots must
        // belong to that authenticated chain before environment/current-root binding.
        for (auto it = j["accepted"].begin(); it != j["accepted"].end(); ++it) {
            const auto historical = toIdentity(it.value()["roles"]["root"]);
            bool found = false;
            for (const auto& root : authenticatedRootChain) if (sameIdentity(historical, root)) { found = true; break; }
            if (!found) return {{}, bad("historical-root")};
        }

        const auto markerEnvironment = (*marker.value)["environment"].get<std::string>();
        if (markerEnvironment != requestedEnvironment || j["environment"].get<std::string>() != requestedEnvironment ||
            j["environment"].get<std::string>() != markerEnvironment) return {{}, bindingBad()};

        // The authenticated chain must be consecutive.
        for (std::size_t i = 1; i < authenticatedRootChain.size(); ++i) {
            const auto& previous = authenticatedRootChain[i - 1];
            const auto& next = authenticatedRootChain[i];
            if (previous.version == std::numeric_limits<std::int64_t>::max() || next.version != previous.version + 1 || sameIdentity(previous, next))
                return {{}, bindingBad()};
        }

        const auto current = toIdentity(j["root"]);
        std::size_t currentIndex = authenticatedRootChain.size();
        for (std::size_t i = 0; i < authenticatedRootChain.size(); ++i)
            if (sameIdentity(current, authenticatedRootChain[i])) { currentIndex = i; break; }
        if (currentIndex == authenticatedRootChain.size()) return {{}, bindingBad()};

        OperationRestriction restriction{NormalOperations{}};
        if (currentIndex + 1 < authenticatedRootChain.size()) {
            restriction = RotateRootOnly{authenticatedRootChain[currentIndex + 1]};
        }
        return {LoadedState{*record.value, std::move(restriction)}, {}};
    } catch (...) {
        return {{}, bad("exception")};
    }
}

Result<Json> ParseEnrollmentMarker(const std::vector<std::uint8_t>& bytes) {
    try {
        auto result = parse(bytes, kMaxMarkerBytes);
        if (!result.value) return result;
        if (!boundedAsciiTree(*result.value) || !validMarker(*result.value) ||
            canonical(*result.value) != std::string(bytes.begin(), bytes.end())) return {{}, bad()};
        return result;
    } catch (...) { return {{}, bad("exception")}; }
}

Result<std::vector<std::uint8_t>> SerializeRecord(const Json& value, const ClockPolicy& clock) {
    try {
        if (!validClock(clock)) return {{}, Failure{"CLOCK_UNTRUSTED", "REQUEST_VALIDATION"}};
        if (!boundedAsciiTree(value) || !validateRecord(value, clock)) return {{}, bad("shape-depth")};
        auto out = bytesOf(canonical(value));
        if (out.size() > kMaxRecordBytes) return {{}, bad("size")};
        return {std::move(out), {}};
    } catch (...) { return {{}, bad("exception")}; }
}

Result<std::vector<std::uint8_t>> SerializeEnrollmentMarker(const Json& value) {
    try {
        if (!boundedAsciiTree(value) || !validMarker(value)) return {{}, bad("shape-depth")};
        auto out = bytesOf(canonical(value));
        if (out.size() > kMaxMarkerBytes) return {{}, bad("size")};
        return {std::move(out), {}};
    } catch (...) { return {{}, bad("exception")}; }
}

#ifdef MOTCHI_CODEC_TESTING
std::string_view DiagnosticForTest(const Failure& failure) noexcept { return failure.diagnostic; }
#endif
} // namespace motchi::native_tuf::codec
