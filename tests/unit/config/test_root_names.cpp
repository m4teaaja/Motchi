// Q06: safe names and the trusted scoped root (MOD-02).
#include <string>

#include "motchi/config/schema.h"
#include "motchi/config/scoped_root.h"
#include "motchi_test.h"
#include "test_support.h"

using namespace motchi;
using namespace motchi::config;

TEST_CASE("preset names: the safe alphabet, length and trailing/leading space rules") {
    for (const char* ok : {"PvP 1", "my-preset_2", "a", "Z", "0", "A B C", "x-_-y"}) CHECK(isValidPresetName(ok));
    CHECK(isValidPresetName(std::string(32, 'a')));
    CHECK(!isValidPresetName(std::string(33, 'a')));
    for (const char* bad : {"", " ", " lead", "trail ", "../evil", "..", ".", "a\\b", "a/b", "a:b", "a.b", "a*b", "a?b",
                            "a\"b", "a<b", "a>b", "a|b", "caf\xC3\xA9", "tab\t", "new\nline", "a%20b", "a;b", "~1"})
        CHECK(!isValidPresetName(bad));
    CHECK(!isValidPresetName(std::string("a\0b", 3)));
}

TEST_CASE("preset names: Windows device names would open a device, not a file") {
    for (const char* dev : {"CON", "con", "Con", "PRN", "AUX", "NUL", "nul", "COM1", "com9", "LPT1", "lpt9"})
        CHECK(!isValidPresetName(dev));
    for (const char* fine : {"COM0", "COM10", "LPT0", "CONSOLE", "NULL", "AUXX", "COM", "my CON", "CON1"})
        CHECK(isValidPresetName(fine));
}

TEST_CASE("scoped root: accepts a normalised absolute local drive path") {
    CHECK(ScopedRoot::make("C:\\Users\\me\\AppData\\Roaming\\Motchi\\config").has_value());
    CHECK(ScopedRoot::make("D:\\a").has_value());
    CHECK(ScopedRoot::make("C:\\Users\\me\\Motchi\\").has_value());   // one trailing separator is harmless
    CHECK(ScopedRoot::make("C:/Users/me/Motchi").has_value());       // forward slashes are normalised
    auto r = ScopedRoot::make("C:\\x\\cfg");
    CHECK(r && r->root().wstring() == L"C:\\x\\cfg");
    CHECK(r->configFile().wstring() == L"C:\\x\\cfg\\config.json");
    CHECK(r->configBackup().wstring() == L"C:\\x\\cfg\\config.json.bak");
    CHECK(r->configBroken().wstring() == L"C:\\x\\cfg\\config.json.broken");
    CHECK(r->lockFile().wstring() == L"C:\\x\\cfg\\.motchi-config.lock");
    CHECK(r->presetsDir().wstring() == L"C:\\x\\cfg\\presets");
    CHECK(r->presetFile("PvP 1").wstring() == L"C:\\x\\cfg\\presets\\PvP 1.json");
    CHECK(r->presetBackup("PvP 1").wstring() == L"C:\\x\\cfg\\presets\\PvP 1.json.bak");
    CHECK(r->futureCopy(7, 0).wstring() == L"C:\\x\\cfg\\config.json.v7.bak");
    CHECK(r->futureCopy(7, 2).wstring() == L"C:\\x\\cfg\\config.json.v7.2.bak");
    // An invalid preset name never produces a path (so nothing can escape the presets directory).
    CHECK(r->presetFile("../evil").empty());
    CHECK(r->presetFile("CON").empty());
    CHECK(r->presetBackup("a\\b").empty());
}

TEST_CASE("scoped root: rejects everything that could leave or alias the scope") {
    const char* bad[] = {"",
                         "relative\\path",
                         ".\\here",
                         "\\rooted",
                         "C:",
                         "C:\\",
                         "C:relative",
                         "C:\\a\\..\\b",
                         "C:\\a\\.\\b",
                         "C:\\a\\..",
                         "C:\\a\\\\b",                   // empty component
                         "\\\\server\\share\\dir",        // UNC
                         "\\\\?\\C:\\a\\b",               // extended-length / device namespace
                         "\\\\.\\C:\\a",
                         "C:\\a\\b:stream",               // alternate data stream
                         "C:\\a\\b:$DATA",
                         "C:\\a\\con",                    // device names
                         "C:\\a\\NUL.txt",
                         "C:\\a\\COM1",
                         "C:\\a\\dir.",                   // Windows strips trailing dots and spaces: an alias
                         "C:\\a\\dir ",
                         "C:\\a\\b?c",
                         "C:\\a\\b*c",
                         "C:\\a\\b<c",
                         "C:\\a\\b|c",
                         "C:\\a\\b\"c"};
    for (const char* p : bad) {
        std::string why;
        CHECK(!ScopedRoot::make(p, &why).has_value());
        CHECK(!why.empty());
    }
    CHECK(!ScopedRoot::make(std::string("C:\\a\\b\x01") + "c").has_value());
    CHECK(!ScopedRoot::make("C:\\" + std::string(200, 'a')).has_value());
    CHECK(!ScopedRoot::make("C:\\" + std::string(101, 'a')).has_value());  // one component above 100
}

TEST_CASE("scoped root: refuses directories that belong to another data domain") {
    for (const char* d : {"trust", "Trust-State", "TUF", "keys", "credentials", "SECRETS", "tokens", "startup", "session",
                          "provisioning"})
        CHECK(!ScopedRoot::make(std::string("C:\\Users\\me\\Motchi\\") + d).has_value());
    CHECK(ScopedRoot::make("C:\\Users\\me\\Motchi\\config").has_value());
    CHECK(ScopedRoot::make("C:\\Users\\me\\Motchi\\settings").has_value());
    CHECK(ScopedRoot::make("C:\\Users\\trust\\Motchi").has_value());  // only the final component names the domain
}

TEST_CASE("scoped root: contains() is lexical and case-insensitive") {
    auto r = ScopedRoot::make("C:\\Users\\me\\cfg");
    CHECK(r->contains("C:\\Users\\me\\cfg"));
    CHECK(r->contains("c:\\users\\ME\\CFG\\config.json"));
    CHECK(r->contains("C:\\Users\\me\\cfg\\presets\\a.json"));
    CHECK(!r->contains("C:\\Users\\me\\cfg2\\config.json"));
    CHECK(!r->contains("C:\\Users\\me"));
    CHECK(!r->contains("C:\\Users\\me\\cfg\\..\\other\\x"));
    CHECK(!r->contains("D:\\Users\\me\\cfg"));
}

MOTCHI_TEST_MAIN()
