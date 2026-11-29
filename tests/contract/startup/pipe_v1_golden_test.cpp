// Q01 startup framing: the C++ reference codec reproduces the Go-generated golden corpus
// (contracts/startup/fixtures/pipe-v1). Every valid frame decodes to the expected canonical line and
// re-encodes to identical bytes; every malformed frame fails with the expected stable error; every
// controller session scenario produces the expected transcript.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "pipe_v1_reference.h"

namespace fs = std::filesystem;
using namespace motchi::contract::pipe;

namespace {

int g_failures = 0;
int g_checks = 0;

bool readFile(const fs::path& p, std::string& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

std::string normalize(std::string s) {
    std::string o;
    for (char c : s)
        if (c != '\r') o.push_back(c);
    return o;
}

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

std::vector<std::string> manifest(const fs::path& p) {
    std::string text;
    std::vector<std::string> lines;
    if (!readFile(p, text)) {
        check(false, "cannot read " + p.string());
        return lines;
    }
    std::istringstream in(normalize(text));
    std::string line;
    while (std::getline(in, line))
        if (!line.empty() && line[0] != '#') lines.push_back(line);
    return lines;
}

std::span<const uint8_t> bytesOf(const std::string& s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), s.size()};
}

void frames(const fs::path& dir) {
    for (const std::string& line : manifest(dir / "MANIFEST.txt")) {
        std::istringstream words(line);
        std::string name, direction;
        words >> name >> direction;
        std::string raw, expect;
        if (!readFile(dir / (name + ".bin"), raw) || !readFile(dir / (name + ".expect"), expect)) {
            check(false, "missing files for " + name);
            continue;
        }
        expect = normalize(expect);
        if (!expect.empty() && expect.back() == '\n') expect.pop_back();
        const Direction d = direction == "c2p" ? Direction::ControllerToProvider : Direction::ProviderToController;
        const DecodeResult r = decode(bytesOf(raw), d, true);
        const std::string got = renderResult(r);
        check(got == expect, name + ": got '" + got + "' want '" + expect + "'");
        if (r.ok) {
            const std::vector<uint8_t> again = encode(r.frame);
            check(std::string(again.begin(), again.end()) == raw, name + ": re-encoding changed the bytes");
        }
    }
}

void sessions(const fs::path& dir) {
    for (const std::string& name : manifest(dir / "MANIFEST.txt")) {
        std::string script, raw, expect;
        if (!readFile(dir / (name + ".script"), script) || !readFile(dir / (name + ".bin"), raw) ||
            !readFile(dir / (name + ".expect"), expect)) {
            check(false, "missing files for session " + name);
            continue;
        }
        std::string transcript, error;
        const bool ran = runScript(normalize(script), bytesOf(raw), transcript, error);
        check(ran, name + ": script error " + error);
        if (ran) check(transcript == normalize(expect), name + ": transcript\n" + transcript);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <contracts/startup/fixtures/pipe-v1>\n", argv[0]);
        return 2;
    }
    const fs::path root(argv[1]);
    frames(root / "frames");
    sessions(root / "sessions");
    std::printf("startup pipe v1 golden (C++): %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 && g_checks > 0 ? 0 : 1;
}
