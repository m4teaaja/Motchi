#include "state.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <limits>
#include <regex>
#include <set>

namespace motchi::native_tuf::state {
namespace {

constexpr std::int64_t kMaxRoleValue = 9'007'199'254'740'991LL;
constexpr std::int64_t kMaxArtifactBytes = 128LL * 1024LL * 1024LL;
constexpr std::int64_t kMaxAssignmentBytes = 8192;

bool integer(const Json& object, std::string_view key, std::int64_t& out) {
    const auto it = object.find(std::string(key));
    if (it == object.end() || (!it->is_number_integer() && !it->is_number_unsigned())) return false;
    if (it->is_number_unsigned()) {
        const auto n = it->get<std::uint64_t>();
        if (n > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return false;
        out = static_cast<std::int64_t>(n);
    } else out = it->get<std::int64_t>();
    return true;
}

bool string(const Json& object, std::string_view key, std::string& out) {
    const auto it = object.find(std::string(key));
    if (it == object.end() || !it->is_string()) return false;
    out = it->get<std::string>();
    return true;
}

bool digest(std::string_view value) {
    return value.size() == 64 && value.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

bool validIdentity(const Json& value, std::int64_t maxBytes, MetadataIdentity* out = nullptr) {
    MetadataIdentity id;
    if (!value.is_object() || !integer(value, "version", id.version) || id.version < 1 || id.version > kMaxRoleValue ||
        !string(value, "sha256", id.sha256) || !digest(id.sha256) || !integer(value, "length", id.length) ||
        id.length < 1 || id.length > maxBytes) return false;
    if (out) *out = std::move(id);
    return true;
}

bool identityAdvances(const Json& next, const Json& old) {
    MetadataIdentity a, b;
    return validIdentity(next, std::numeric_limits<std::int64_t>::max(), &a) &&
        validIdentity(old, std::numeric_limits<std::int64_t>::max(), &b) &&
        (a.version > b.version || a.version == b.version && a.sha256 == b.sha256 && a.length == b.length);
}

bool validEnvironment(const Json& value) {
    if (!value.is_string()) return false;
    const std::string environment = value.get<std::string>();
    return environment == "local" || environment == "test" || environment == "staging" || environment == "production";
}

bool validChannel(std::string_view value) { return value == "stable" || value == "beta" || value == "dev"; }

bool targetValid(const Json& target) {
    std::string name, hash;
    std::int64_t length{};
    if (!string(target, "name", name) || !string(target, "sha256", hash) || !digest(hash) ||
        !integer(target, "length", length) || length < 1 || length > kMaxArtifactBytes) return false;
    const std::string prefix = hash + ".";
    if (!name.starts_with(prefix)) return false;
    const std::string_view suffix(name.data() + prefix.size(), name.size() - prefix.size());
    if (suffix.empty() || suffix.size() > 96 || suffix.back() == '.') return false;
    if (!((suffix.front() >= 'a' && suffix.front() <= 'z') || (suffix.front() >= '0' && suffix.front() <= '9'))) return false;
    return std::all_of(suffix.begin(), suffix.end(), [](unsigned char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-';
    });
}

bool customValid(const Json& custom) {
    std::string environment, product, artifactKind, displayVersion, platform, channel, sourceCommit;
    std::int64_t schema{}, promotion{}, abiMajor{}, abiMin{}, abiMax{}, minBuild{};
    static const std::regex semver(R"(^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?$)");
    if (!integer(custom, "schema", schema) || schema != 1 ||
        !string(custom, "environment", environment) || !validEnvironment(Json(environment)) ||
        !string(custom, "product", product) || product != "motchi" ||
        !string(custom, "artifactKind", artifactKind) || artifactKind != "standalone-runtime-exe" ||
        !string(custom, "displayVersion", displayVersion) || displayVersion.size() > 64 || !std::regex_match(displayVersion, semver) ||
        !string(custom, "platform", platform) || platform != "windows-x64" ||
        !string(custom, "channel", channel) || !validChannel(channel) ||
        !integer(custom, "promotionOrdinal", promotion) || promotion < 1 || promotion > kMaxRoleValue ||
        !string(custom, "sourceCommit", sourceCommit) || sourceCommit.size() != 40 ||
        sourceCommit.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
    const Json abi = custom.value("runtimeAbi", Json{});
    const Json compatibility = custom.value("compatibility", Json{});
    if (!integer(abi, "major", abiMajor) || !integer(abi, "minMinor", abiMin) ||
        !integer(abi, "maxMinor", abiMax) || abiMajor != 1 || abiMin < 0 || abiMax > 65535 || abiMin > abiMax ||
        !integer(compatibility, "minOsBuild", minBuild) || minBuild < 22000 || minBuild > 99999) return false;
    const Json profiles = custom.value("profiles", Json{});
    return profiles.is_array() && profiles.size() == 1 && profiles[0].is_string() &&
        profiles[0].get<std::string>() == "standalone-dev-windows-x64";
}

bool assignmentValid(const Json& assignment, std::string_view channel, const Json& target) {
    std::string name, hash, targetName;
    std::int64_t length{}, targetLength{};
    if (!string(assignment, "name", name) || !string(assignment, "sha256", hash) || !digest(hash) ||
        !integer(assignment, "length", length) || length < 1 || length > kMaxAssignmentBytes ||
        !string(target, "name", targetName) || !integer(target, "length", targetLength)) return false;
    return name == std::string(channel) + "/" + targetName + ".assignment.json" && targetLength >= 1;
}

bool roleValid(const Json& roles) {
    return roles.is_object() && validIdentity(roles.value("root", Json{}), 512000) &&
        validIdentity(roles.value("timestamp", Json{}), 16384) &&
        validIdentity(roles.value("snapshot", Json{}), 2000000) &&
        validIdentity(roles.value("targets", Json{}), 5000000) &&
        validIdentity(roles.value("channel", Json{}), 5000000);
}

bool sharedAdvances(const Json& next, const Json& old) {
    for (const char* key : {"root", "timestamp", "snapshot", "targets"}) {
        if (!identityAdvances(next.value(key, Json{}), old.value(key, Json{}))) return false;
    }
    return true;
}

bool clockValid(const ClockPolicy& clock) {
    return clock.earliestUnixNano >= 1 && clock.latestUnixNano > clock.earliestUnixNano &&
        clock.maxRegressionNano >= 0 && clock.maxRegressionNano < clock.latestUnixNano - clock.earliestUnixNano;
}

bool stateValid(const Json& state, const ClockPolicy& clock) {
    std::int64_t schema{}, last{};
    if (!state.is_object() || !integer(state, "schema", schema) || schema != 3 ||
        !validEnvironment(state.value("environment", Json{})) ||
        !validIdentity(state.value("root", Json{}), 512000) ||
        !integer(state, "lastTrustedUnixNano", last) || last < clock.earliestUnixNano || last > clock.latestUnixNano ||
        !state.contains("accepted") || !state["accepted"].is_object() ||
        !state.contains("applicability") || !state["applicability"].is_object()) return false;

    const auto& accepted = state["accepted"];
    for (auto it = accepted.begin(); it != accepted.end(); ++it) {
        const Json& a = it.value();
        std::string channel;
        std::int64_t ordinal{}, acceptedAt{};
        if (!validChannel(it.key()) || !string(a, "channel", channel) || channel != it.key() ||
            !integer(a, "promotionOrdinal", ordinal) || ordinal < 1 || ordinal > kMaxRoleValue ||
            !targetValid(a.value("target", Json{})) || !roleValid(a.value("roles", Json{})) ||
            !identityAdvances(state["root"], a["roles"]["root"]) ||
            !integer(a, "acceptedAtUnixNano", acceptedAt) || acceptedAt < clock.earliestUnixNano || acceptedAt > last) return false;
        for (auto jt = accepted.begin(); jt != accepted.end(); ++jt) {
            if (!sharedAdvances(a.value("roles", Json{}), jt.value().value("roles", Json{})) &&
                !sharedAdvances(jt.value().value("roles", Json{}), a.value("roles", Json{}))) return false;
        }
    }
    for (auto it = state["applicability"].begin(); it != state["applicability"].end(); ++it) {
        const Json& floor = it.value();
        if (!validChannel(it.key()) || !accepted.contains(it.key()) || !floor.is_object() ||
            !targetValid(floor.value("target", Json{})) || !validIdentity(floor.value("channelRole", Json{}), 5000000)) return false;
        std::string assignmentName, assignmentHash, expiry;
        std::int64_t assignmentLength{};
        const Json assignment = floor.value("assignmentTarget", Json{});
        if (!string(assignment, "name", assignmentName) ||
            !string(assignment, "sha256", assignmentHash) || !digest(assignmentHash) ||
            !integer(assignment, "length", assignmentLength) || assignmentLength < 1 || assignmentLength > kMaxAssignmentBytes ||
            !assignmentValid(assignment, it.key(), floor["target"]) ||
            !string(floor, "applicabilityExpiresAt", expiry) || expiry.size() != 20 || expiry.back() != 'Z' ||
            !ParseGoTime(expiry)) return false;
        std::int64_t ordinal{}, acceptedOrdinal{};
        if (!integer(floor, "promotionOrdinal", ordinal) || !integer(accepted[it.key()], "promotionOrdinal", acceptedOrdinal) ||
            ordinal < 1 || ordinal > acceptedOrdinal || !identityAdvances(accepted[it.key()]["roles"]["channel"], floor["channelRole"])) return false;
        if (ordinal == acceptedOrdinal && (floor["target"] != accepted[it.key()]["target"] ||
            floor["channelRole"] != accepted[it.key()]["roles"]["channel"])) return false;
    }
    return true;
}

Outcome fail(const Json& original, std::string error) { return Outcome{false, std::move(error), original}; }

std::string candidateError(const Json& state, const ClockPolicy& clock, std::int64_t now,
                           std::string_view operationEnvironment, const Verified& v) {
    if (!clockValid(clock)) return "clock";
    std::int64_t last{};
    if (!integer(state, "lastTrustedUnixNano", last) || !stateValid(state, clock)) return "invalid";
    const auto effective = effectiveTrustedNano(clock, now, last);
    if (!effective) return "clock";
    if (!targetValid(v.identity) || !roleValid(v.roles) || !v.custom.is_object() || !v.applicability.is_object()) return "invalid";
    std::string environment, channel, stateEnvironment;
    std::int64_t promotion{};
    if (!customValid(v.custom) || !string(v.custom, "environment", environment) ||
        !string(state, "environment", stateEnvironment) || environment != stateEnvironment || environment != operationEnvironment ||
        !string(v.custom, "channel", channel) || !validChannel(channel) ||
        !integer(v.custom, "promotionOrdinal", promotion) || promotion < 1 || promotion > kMaxRoleValue ||
        !validIdentity(v.roles.value("root", Json{}), 512000)) return "invalid";
    const GoTime effectiveTime{*effective / 1'000'000'000LL,
        static_cast<std::int32_t>(*effective % 1'000'000'000LL)};
    if (effectiveTime >= v.expires) return "expired";
    std::string appEnvironment, appChannel, source, appSource, evidence;
    std::int64_t appPromotion{};
    if (!string(v.applicability, "Environment", appEnvironment) || appEnvironment != environment ||
        !string(v.applicability, "Channel", appChannel) || appChannel != channel ||
        !integer(v.applicability, "Promotion", appPromotion) || appPromotion != promotion ||
        !string(v.custom, "sourceCommit", source) || !string(v.applicability, "SourceCommit", appSource) || source != appSource ||
        !string(v.applicability, "EvidenceSHA256", evidence) || !digest(evidence) ||
        v.applicability.value("Target", Json{}) != v.identity ||
        v.applicability.value("ChannelRole", Json{}) != v.roles["channel"] ||
        !assignmentValid(v.applicability.value("AssignmentTarget", Json{}), channel, v.identity)) return "invalid";
    if (effectiveTime >= v.expires || v.applicabilityExpiresAt.empty()) return "expired";
    const auto expires = ParseGoTime(v.applicabilityExpiresAt);
    if (!expires || v.expires > *expires) return "invalid";
    return "";
}

std::string floorError(const Json& state, const Verified& v) {
    if (v.roles.value("root", Json{}) != state.value("root", Json{})) return "rollback";
    const auto& accepted = state["accepted"];
    for (auto it = accepted.begin(); it != accepted.end(); ++it) {
        if (!sharedAdvances(v.roles, it.value()["roles"])) return "rollback";
    }
    const std::string channel = v.custom["channel"].get<std::string>();
    const std::int64_t ordinal = v.custom["promotionOrdinal"].get<std::int64_t>();
    const Json& target = v.identity;
    const Json& channelRole = v.roles["channel"];
    auto old = accepted.find(channel);
    if (old != accepted.end()) {
        const std::int64_t oldOrdinal = old->value("promotionOrdinal", std::int64_t{});
        if (ordinal < oldOrdinal || !identityAdvances(channelRole, old->at("roles").at("channel")) ||
            ordinal == oldOrdinal && (target != old->at("target") || channelRole != old->at("roles").at("channel")) ||
            ordinal > oldOrdinal && channelRole["version"] <= old->at("roles").at("channel").at("version")) return "rollback";
    }
    const auto& applicable = state["applicability"];
    auto oldApp = applicable.find(channel);
    if (oldApp != applicable.end()) {
        std::int64_t oldOrdinal = oldApp->value("promotionOrdinal", std::int64_t{});
        const bool same = oldApp->value("assignmentTarget", Json{}) == v.applicability["AssignmentTarget"] &&
            oldApp->value("target", Json{}) == target && oldOrdinal == ordinal &&
            oldApp->value("channelRole", Json{}) == channelRole &&
            oldApp->value("applicabilityExpiresAt", std::string{}) == v.applicabilityExpiresAt;
        if (ordinal < oldOrdinal || (ordinal == oldOrdinal && !same) ||
            (ordinal > oldOrdinal && channelRole["version"] <= oldApp->at("channelRole").at("version"))) return "rollback";
    } else if (old != accepted.end() && ordinal == old->value("promotionOrdinal", std::int64_t{}) &&
        (target != old->at("target") || channelRole != old->at("roles").at("channel"))) return "rollback";
    return "";
}

Outcome transaction(const Json& state, const ClockPolicy& clock, std::int64_t now,
                    std::string_view environment, const Verified& v, bool commit) {
    const std::string invalid = candidateError(state, clock, now, environment, v);
    if (!invalid.empty()) return fail(state, invalid);
    if (const std::string error = floorError(state, v); !error.empty()) return fail(state, error);
    if (!commit) return Outcome{true, {}, state};
    std::int64_t last{};
    (void)integer(state, "lastTrustedUnixNano", last);
    const auto effective = effectiveTrustedNano(clock, now, last);
    if (!effective || GoTime{*effective / 1'000'000'000LL,
            static_cast<std::int32_t>(*effective % 1'000'000'000LL)} >= v.expires) {
        return fail(state, effective ? "expired" : "clock");
    }
    Json next = state;
    const std::string channel = v.custom["channel"].get<std::string>();
    const std::int64_t ordinal = v.custom["promotionOrdinal"].get<std::int64_t>();
    next["lastTrustedUnixNano"] = *effective;
    next["accepted"][channel] = Json{{"target", v.identity}, {"promotionOrdinal", ordinal},
        {"channel", channel}, {"roles", v.roles}, {"acceptedAtUnixNano", *effective}};
    next["applicability"][channel] = Json{{"assignmentTarget", v.applicability["AssignmentTarget"]},
        {"target", v.identity}, {"promotionOrdinal", ordinal}, {"channelRole", v.roles["channel"]},
        {"applicabilityExpiresAt", v.applicabilityExpiresAt}};
    return Outcome{true, {}, std::move(next)};
}

} // namespace

std::optional<GoTime> ParseGoTime(std::string_view value) {
    if (value.size() < 20 || value[4] != '-' || value[7] != '-' || value[10] != 'T' ||
        value[13] != ':' || value[16] != ':') return std::nullopt;
    auto part = [&](std::size_t start, std::size_t count, int& result) {
        if (start + count > value.size()) return false;
        auto p = std::from_chars(value.data() + start, value.data() + start + count, result);
        return p.ec == std::errc{} && p.ptr == value.data() + start + count;
    };
    int y{}, m{}, d{}, hh{}, mm{}, ss{};
    if (!part(0, 4, y) || !part(5, 2, m) || !part(8, 2, d) || !part(11, 2, hh) ||
        !part(14, 2, mm) || !part(17, 2, ss) || y < 0 || y > 9999 || m < 1 || m > 12 ||
        d < 1 || hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59) return std::nullopt;
    std::size_t pos = 19;
    int nanos = 0;
    if (pos < value.size() && (value[pos] == '.' || value[pos] == ',')) {
        ++pos;
        std::size_t digits = 0;
        while (pos < value.size() && value[pos] >= '0' && value[pos] <= '9') {
            if (digits < 9) nanos = nanos * 10 + (value[pos] - '0');
            ++digits; ++pos;
        }
        if (digits == 0 || digits > 9) return std::nullopt;
        while (digits++ < 9) nanos *= 10;
    }
    int offsetSeconds = 0;
    if (pos < value.size() && value[pos] == 'Z') ++pos;
    else if (pos + 6 == value.size() && (value[pos] == '+' || value[pos] == '-') && value[pos + 3] == ':') {
        int oh{}, om{};
        if (!part(pos + 1, 2, oh) || !part(pos + 4, 2, om) || oh < 0 || oh > 23 || om < 0 || om > 59) return std::nullopt;
        offsetSeconds = (oh * 60 + om) * 60 * (value[pos] == '+' ? 1 : -1);
        pos += 6;
    } else return std::nullopt;
    if (pos != value.size()) return std::nullopt;
    const std::chrono::year_month_day date{std::chrono::year{y}, std::chrono::month{static_cast<unsigned>(m)},
                                           std::chrono::day{static_cast<unsigned>(d)}};
    if (!date.ok()) return std::nullopt;
    const auto days = std::chrono::sys_days{date}.time_since_epoch().count();
    const std::int64_t seconds = days * 86400LL + hh * 3600LL + mm * 60LL + ss - offsetSeconds;
    return GoTime{seconds, nanos};
}

std::optional<std::int64_t> GoTimeToUnixNano(std::string_view value) {
    const auto parsed = ParseGoTime(value);
    if (!parsed) return std::nullopt;
    constexpr std::int64_t scale = 1'000'000'000LL;
    constexpr std::int64_t maxSeconds = std::numeric_limits<std::int64_t>::max() / scale;
    constexpr std::int64_t maxNanos = std::numeric_limits<std::int64_t>::max() % scale;
    constexpr std::int64_t minSeconds = -9'223'372'037LL;
    constexpr std::int64_t minNanos = 145'224'192LL;
    if (parsed->unixSeconds > maxSeconds || parsed->unixSeconds < minSeconds ||
        (parsed->unixSeconds == maxSeconds && parsed->nanoseconds > maxNanos) ||
        (parsed->unixSeconds == minSeconds && parsed->nanoseconds < minNanos)) return std::nullopt;
    if (parsed->unixSeconds == minSeconds) {
        return std::numeric_limits<std::int64_t>::min() + (parsed->nanoseconds - minNanos);
    }
    return parsed->unixSeconds * scale + parsed->nanoseconds;
}

std::optional<Json> StateFromGoJson(const Json& value) { return value.is_object() ? std::optional<Json>(value) : std::nullopt; }

std::optional<ClockPolicy> ClockFromGoJson(const Json& value) {
    if (!value.is_object()) return std::nullopt;
    std::string earliest, latest;
    if (!string(value, "Earliest", earliest) || !string(value, "Latest", latest)) return std::nullopt;
    const auto lo = GoTimeToUnixNano(earliest), hi = GoTimeToUnixNano(latest);
    std::int64_t regression{};
    if (!lo || !hi || !integer(value, "MaxRegression", regression) || regression < 0) return std::nullopt;
    ClockPolicy clock{*lo, *hi, regression};
    return clockValid(clock) ? std::optional<ClockPolicy>(clock) : std::nullopt;
}

std::optional<Verified> VerifiedFromGoJson(const Json& value) {
    if (!value.is_object()) return std::nullopt;
    Verified v;
    MetadataIdentity root;
    if (!validIdentity(value.value("roles", Json{}).value("root", Json{}), 512000, &root) ||
        !value.contains("identity") || !value["identity"].is_object() ||
        !value.contains("custom") || !value["custom"].is_object() ||
        !value.contains("applicability") || !value["applicability"].is_object() ||
        !value.contains("roles") || !roleValid(value["roles"])) return std::nullopt;
    std::string expires;
    if (!string(value, "expires", expires)) return std::nullopt;
    const auto expiresTime = ParseGoTime(expires);
    std::string appExpires;
    if (!string(value["applicability"], "Expires", appExpires)) return std::nullopt;
    const auto appExpiresTime = ParseGoTime(appExpires);
    if (!expiresTime || !appExpiresTime) return std::nullopt;
    v.root = std::move(root); v.identity = value["identity"]; v.custom = value["custom"];
    v.applicability = value["applicability"]; v.roles = value["roles"];
    v.expires = *expiresTime;
    // The Go state schema stores applicability expiry at whole-second precision.
    const std::int64_t seconds = appExpiresTime->unixSeconds;
    std::int64_t days = seconds / 86400LL;
    if (seconds % 86400LL < 0) --days;
    const auto date = std::chrono::year_month_day{std::chrono::sys_days{std::chrono::days{days}}};
    const std::int64_t daytime = seconds - days * 86400LL;
    char buffer[21]{};
    std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02uT%02lld:%02lld:%02lldZ", int(date.year()),
        unsigned(date.month()), unsigned(date.day()), static_cast<long long>(daytime / 3600),
        static_cast<long long>((daytime / 60) % 60), static_cast<long long>(daytime % 60));
    v.applicabilityExpiresAt = buffer;
    return v;
}

std::optional<std::int64_t> effectiveTrustedNano(const ClockPolicy& clock,
                                                std::int64_t operationNowNano,
                                                std::int64_t lastTrustedNano) {
    if (!clockValid(clock) || operationNowNano < clock.earliestUnixNano || operationNowNano > clock.latestUnixNano) return std::nullopt;
    if (lastTrustedNano != 0) {
        if (lastTrustedNano < clock.earliestUnixNano || lastTrustedNano > clock.latestUnixNano ||
            lastTrustedNano > (operationNowNano > std::numeric_limits<std::int64_t>::max() - clock.maxRegressionNano
                ? std::numeric_limits<std::int64_t>::max()
                : operationNowNano + clock.maxRegressionNano)) return std::nullopt;
        if (operationNowNano < lastTrustedNano) operationNowNano = lastTrustedNano;
    }
    return operationNowNano;
}

Outcome checkApplicable(const Json& state, const ClockPolicy& clock, std::int64_t now,
                        std::string_view environment, const Verified& verified) {
    return transaction(state, clock, now, environment, verified, false);
}

Outcome acceptApplicable(const Json& state, const ClockPolicy& clock, std::int64_t now,
                         std::string_view environment, const Verified& verified) {
    return transaction(state, clock, now, environment, verified, true);
}

Outcome rotateRoot(const Json& state, const ClockPolicy& clock, std::int64_t now,
                   std::string_view environment, const AuthenticatedRootRotation& rotation) {
    if (!stateValid(state, clock)) return fail(state, "invalid");
    std::string stateEnvironment;
    if (!validEnvironment(Json(std::string(environment))) || !string(state, "environment", stateEnvironment) ||
        stateEnvironment != environment) return fail(state, "invalid");
    std::int64_t last{};
    (void)integer(state, "lastTrustedUnixNano", last);
    const auto effective = effectiveTrustedNano(clock, now, last);
    if (!effective) return fail(state, "clock");
    const Json current = state.value("root", Json{});
    const Json previous = rotation.previousRoot;
    const Json nextRoot = rotation.nextRoot;
    MetadataIdentity previousId, nextId;
    MetadataIdentity currentId;
    if (!validIdentity(current, 512000, &currentId) || !validIdentity(previous, 512000, &previousId) ||
        !validIdentity(nextRoot, 512000, &nextId) || previous != current ||
        nextId.version != previousId.version + 1 || nextId.sha256 == previousId.sha256) return fail(state, "rollback");
    Json next = state;
    next["root"] = nextRoot;
    next["lastTrustedUnixNano"] = *effective;
    return Outcome{true, {}, std::move(next)};
}

} // namespace motchi::native_tuf::state
