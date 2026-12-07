#include "state.hpp"

#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace motchi::native_tuf::state;

namespace {

Json readFile(const char* path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open fixture");
    Json value;
    input >> value;
    return value;
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("usage: native_state_test <oracle-vectors.json>");
        const Json vectors = readFile(argv[1]);
        require(vectors.is_array() && vectors.size() == 8, "oracle fixture must contain eight focused cases");
        std::size_t count = 0;
        for (const Json& vector : vectors) {
            const Json& input = vector.at("input");
            const Json& expected = vector.at("expected");
            const auto adaptedState = StateFromGoJson(input.at("state"));
            require(adaptedState.has_value(), "Go State adapter rejected a fixture");
            const Json state = *adaptedState;
            const auto clock = ClockFromGoJson(input.at("clock"));
            const auto verified = VerifiedFromGoJson(vector.at("authenticated"));
            require(clock.has_value() && verified.has_value(), "Go oracle adapter rejected a fixture");
            const auto now = GoTimeToUnixNano(input.at("now").get<std::string>());
            require(now.has_value(), "Go operation time did not parse exactly");
            const std::string environment = input.at("host").at("Environment").get<std::string>();

            Json working = state;
            const std::string name = vector.at("name").get<std::string>();
            if (name == "sequential-root-rotation") {
                const Json nextRoot{{"version", verified->root.version}, {"sha256", verified->root.sha256},
                                    {"length", verified->root.length}};
                const AuthenticatedRootRotation rotation{state.at("root"), nextRoot};
                const Outcome rotated = rotateRoot(working, *clock, *now, environment, rotation);
                require(rotated.accepted && rotated.state.at("root") == nextRoot,
                        "root rotation failed continuity or did not commit the authenticated root");
                working = rotated.state;
            }

            const Outcome preflight = checkApplicable(working, *clock, *now, environment, *verified);
            const bool oracleAllows = expected.at("stage") == "accepted";
            if (preflight.accepted != oracleAllows) {
                throw std::runtime_error("Go oracle preflight acceptance differs for " + name + ": " + preflight.error);
            }
            if (!oracleAllows) {
                require(preflight.error == expected.at("error").get<std::string>(), "Go oracle preflight error differs");
                require(preflight.state == working, "rejected preflight changed state");
                const Outcome rejectedCommit = acceptApplicable(working, *clock, *now, environment, *verified);
                require(!rejectedCommit.accepted && rejectedCommit.error == preflight.error && rejectedCommit.state == working,
                        "rejected acceptance published partial state");
            } else {
                const Outcome accepted = acceptApplicable(working, *clock, *now, environment, *verified);
                require(accepted.accepted && accepted.state == expected.at("state"),
                        "accepted state differs from Go oracle output");
            }
            ++count;
        }

        const Json sample = vectors.front().at("input").at("state");
        const auto clock = ClockFromGoJson(vectors.front().at("input").at("clock"));
        require(clock.has_value(), "missing test clock");
        std::int64_t last = sample.at("lastTrustedUnixNano").get<std::int64_t>();
        const auto regressed = effectiveTrustedNano(*clock, last - 1, last);
        require(regressed && *regressed == last, "permitted clock regression did not clamp at exact nanoseconds");
        const auto boundary = effectiveTrustedNano(*clock, last - clock->maxRegressionNano, last);
        require(boundary && *boundary == last, "inclusive maximum regression boundary was rejected");
        const auto tooFar = effectiveTrustedNano(*clock, last - clock->maxRegressionNano - 1, last);
        require(!tooFar, "clock regression beyond configured allowance was accepted");
        const auto exactNano = GoTimeToUnixNano("2026-11-29T12:00:00.000000001Z");
        const auto offsetTime = GoTimeToUnixNano("2026-11-29T13:00:00+01:00");
        require(exactNano && *exactNano == last + 1 && offsetTime && *offsetTime == last,
                "Go RFC3339Nano adapter lost precision or offset semantics");

        const Json& expiryVector = vectors.front();
        const auto expiryState = *StateFromGoJson(expiryVector.at("input").at("state"));
        const auto expiryClock = *ClockFromGoJson(expiryVector.at("input").at("clock"));
        const auto expiryVerified = *VerifiedFromGoJson(expiryVector.at("authenticated"));
        const auto expiryEnvironment = expiryVector.at("input").at("host").at("Environment").get<std::string>();
        const auto expiryNano = GoTimeToUnixNano(expiryVector.at("authenticated").at("expires").get<std::string>());
        require(expiryNano.has_value(), "fixture expiry did not fit the Go Unix-nanosecond range");
        const auto expired = checkApplicable(expiryState, expiryClock, *expiryNano,
                                             expiryEnvironment, expiryVerified);
        require(!expired.accepted && expired.error == "expired" && expired.state == expiryState,
                "expiry equality was not rejected without state change");
        const auto outsideClock = checkApplicable(expiryState, expiryClock, expiryClock.latestUnixNano + 1,
                                                 expiryEnvironment, expiryVerified);
        require(!outsideClock.accepted && outsideClock.error == "clock" && outsideClock.state == expiryState,
                "out-of-window time was not rejected without state change");
        Json skippedRoot = expiryState.at("root");
        skippedRoot["version"] = skippedRoot.at("version").get<std::int64_t>() + 2;
        const auto rotationNow = GoTimeToUnixNano(expiryVector.at("input").at("now").get<std::string>());
        require(rotationNow.has_value(), "root rotation clock did not parse");
        const Outcome rejectedRotation = rotateRoot(expiryState, expiryClock, *rotationNow,
            expiryEnvironment, AuthenticatedRootRotation{expiryState.at("root"), skippedRoot});
        require(!rejectedRotation.accepted && rejectedRotation.error == "rollback" && rejectedRotation.state == expiryState,
                "non-consecutive root result reset or partially changed trust state");

        Json nextRoot = expiryState.at("root");
        nextRoot["version"] = nextRoot.at("version").get<std::int64_t>() + 1;
        std::string nextDigest = nextRoot.at("sha256").get<std::string>();
        nextDigest[0] = nextDigest[0] == '0' ? '1' : '0';
        nextRoot["sha256"] = nextDigest;
        const Outcome committedRotation = rotateRoot(expiryState, expiryClock, *rotationNow,
            expiryState.at("environment").get<std::string>(),
            AuthenticatedRootRotation{expiryState.at("root"), nextRoot});
        require(committedRotation.accepted && committedRotation.state.at("root") == nextRoot,
                "authenticated root rotation did not persist using the stored environment");
        const auto wrongHost = checkApplicable(committedRotation.state, expiryClock, *rotationNow,
            "staging", expiryVerified);
        require(!wrongHost.accepted && wrongHost.error == "invalid" &&
                    wrongHost.state == committedRotation.state,
                "wrong host environment did not reject after retaining the committed root rotation");

        const auto beforeUnixNanoRange = GoTimeToInstant("1450-01-01T00:00:00Z");
        const auto afterUnixNanoRange = GoTimeToInstant("2500-01-01T00:00:00Z");
        require(beforeUnixNanoRange && afterUnixNanoRange && beforeUnixNanoRange->unixSeconds < 0 &&
                    afterUnixNanoRange->unixSeconds > std::numeric_limits<std::int64_t>::max() / 1'000'000'000LL,
                "wide expiry adapter did not preserve RFC3339 dates outside Unix nanoseconds");

        const auto maxNano = std::numeric_limits<std::int64_t>::max();
        const Json boundaryClock{{"Earliest", "1970-01-01T00:00:00.000000001Z"},
            {"Latest", "2262-04-11T23:47:16.854775807Z"}, {"MaxRegression", maxNano - 2}};
        require(ClockFromGoJson(boundaryClock).has_value(), "valid maximum Unix-nanosecond clock was rejected");
        Json equalRegression = boundaryClock;
        equalRegression["MaxRegression"] = maxNano - 1;
        require(!ClockFromGoJson(equalRegression), "clock allowed regression equal to its range");
        Json zeroEarliest = boundaryClock;
        zeroEarliest["Earliest"] = "1970-01-01T00:00:00Z";
        require(!ClockFromGoJson(zeroEarliest), "clock allowed an earliest bound below one nanosecond");
        Json overflowLatest = boundaryClock;
        overflowLatest["Latest"] = "2262-04-11T23:47:16.854775808Z";
        require(!ClockFromGoJson(overflowLatest), "clock accepted a latest bound above INT64_MAX Unix nanoseconds");
        std::cout << "PASS native in-memory trust-state cases=" << count << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL native in-memory trust-state: " << error.what() << "\n";
        return 1;
    }
}
