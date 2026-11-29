// Q06: atomic temp/flush/replace writes, interrupted writes (fault injection), backups and temp-file boundaries.
#include <string>

#include "motchi/config/atomic_write.h"
#include "../model/motchi_test.h"
#include "test_support.h"

using namespace motchi;
using namespace motchi::config;
using namespace motchi::test;

namespace {
std::string dirOf(const TempDir& d) {
    fs::create_directories(d.path() / "w");
    return (d.path() / "w").string();
}
size_t tempCount(const fs::path& dir) {
    size_t n = 0;
    for (const auto& name : fileNames(dir))
        if (isTempFileName(name)) ++n;
    return n;
}
}  // namespace

TEST_CASE("atomic write: new file, then replace keeps the previous content as the backup") {
    TempDir t("atomic1");
    const fs::path dir = dirOf(t);
    auto real = defaultFileSystem();
    const fs::path target = dir / "config.json", bak = dir / "config.json.bak";
    CHECK(writeFileAtomic(*real, target, "one", &bak).ok());
    CHECK(readAll(target) == "one" && !fileExists(bak));  // nothing to back up yet
    CHECK(writeFileAtomic(*real, target, "two", &bak).ok());
    CHECK(readAll(target) == "two" && readAll(bak) == "one");
    CHECK(writeFileAtomic(*real, target, "three", &bak).ok());
    CHECK(readAll(target) == "three" && readAll(bak) == "two");
    CHECK(writeFileAtomic(*real, target, "four", nullptr).ok());  // no backup requested: bak untouched
    CHECK(readAll(target) == "four" && readAll(bak) == "two");
    CHECK(tempCount(dir) == 0);
    CHECK(writeFileAtomic(*real, target, "", nullptr).ok() && readAll(target).empty());  // empty content is valid
    const std::string big(1u << 20, 'x');
    CHECK(writeFileAtomic(*real, target, big, nullptr).ok() && readAll(target) == big);
}

TEST_CASE("atomic write: the temporary file is exclusive, unique and next to its target") {
    TempDir t("atomic2");
    const fs::path dir = dirOf(t);
    FaultFs fault;
    const fs::path target = dir / "config.json";
    CHECK(writeFileAtomic(fault, target, "a", nullptr).ok());
    CHECK(writeFileAtomic(fault, target, "b", nullptr).ok());
    CHECK(fault.count("writeNew config.json.tmp") == 2);
    CHECK(fault.log()[0].rfind("writeNew config.json.tmp", 0) == 0);  // "<target>.tmp<pid>-<n>" ...
    CHECK(fault.log()[0].find(" in w") != std::string::npos);          // ... in the target's own directory
    // Two writers never share a temp name: the suffix embeds the process id and a counter.
    auto real = defaultFileSystem();
    const std::string a = real->tempSuffix(), b = real->tempSuffix();
    CHECK(a != b && a.rfind("tmp", 0) == 0 && a.find('-') != std::string::npos);
    CHECK(isTempFileName("config.json." + a));
    // An exclusive create never overwrites: a pre-existing file at the temp name is an error, not data loss.
    writeAll(dir / "x.tmp1-1", "precious");
    CHECK(real->writeNew(dir / "x.tmp1-1", "new").code == IoCode::AlreadyExists);
    CHECK(readAll(dir / "x.tmp1-1") == "precious");
}

TEST_CASE("interrupted write: disk full on the temp file leaves the old content and no temp file") {
    TempDir t("atomic3");
    const fs::path dir = dirOf(t);
    FaultFs fault;
    const fs::path target = dir / "config.json", bak = dir / "config.json.bak";
    CHECK(writeFileAtomic(fault, target, "old", &bak).ok());
    fault.add({Op::WriteNew, 0, 1, IoCode::DiskFull});
    IoStatus st = writeFileAtomic(fault, target, "new", &bak);
    CHECK(!st.ok() && st.code == IoCode::DiskFull);
    CHECK(readAll(target) == "old");
    CHECK(tempCount(dir) == 0);
    CHECK(fault.sleeps() == 0);  // a full disk is not retried
    CHECK(writeFileAtomic(fault, target, "new", &bak).ok());  // and the next write works
    CHECK(readAll(target) == "new" && readAll(bak) == "old");
}

TEST_CASE("interrupted write: torn temp file (crash mid-write) never reaches the target; orphans are cleaned") {
    TempDir t("atomic4");
    const fs::path dir = dirOf(t);
    const fs::path target = dir / "config.json", bak = dir / "config.json.bak";
    {
        auto real = defaultFileSystem();
        CHECK(writeFileAtomic(*real, target, "{\"version\":1,\"good\":true}", &bak).ok());
    }
    FaultFs crashing;
    crashing.add({Op::WriteNew, 0, 1, IoCode::Injected, Mode::TornWrite});
    const std::string next = "{\"version\":1,\"good\":false,\"padding\":\"" + std::string(400, 'p') + "\"}";
    CHECK(!writeFileAtomic(crashing, target, next, &bak).ok());
    CHECK(crashing.crashed());
    CHECK(readAll(target) == "{\"version\":1,\"good\":true}");  // byte-identical to before
    CHECK(tempCount(dir) == 1);                                  // the half-written temp is left, as after a real crash
    for (const auto& n : fileNames(dir))
        if (isTempFileName(n)) CHECK(readAll(dir / n).size() == next.size() / 2);

    // Restart: the single writer removes its own orphans, only those, and only next to its own targets.
    writeAll(dir / "other.tmp12-3", "foreign");   // not a name this store generates
    writeAll(dir / "config.json.txt", "foreign");  // not a temp name at all
    auto real = defaultFileSystem();
    const size_t removed =
        removeOrphanTemps(*real, dir, [](std::string_view base) { return base == "config.json"; });
    CHECK(removed == 1);
    CHECK(tempCount(dir) == 1 && fileExists(dir / "other.tmp12-3") && fileExists(dir / "config.json.txt"));
    CHECK(readAll(target) == "{\"version\":1,\"good\":true}");
}

TEST_CASE("interrupted write: crash between the temp write and the replace") {
    TempDir t("atomic5");
    const fs::path dir = dirOf(t);
    const fs::path target = dir / "config.json", bak = dir / "config.json.bak";
    auto real = defaultFileSystem();
    CHECK(writeFileAtomic(*real, target, "v1", &bak).ok());
    CHECK(writeFileAtomic(*real, target, "v2", &bak).ok());
    FaultFs crashing;
    crashing.add({Op::Replace, 0, 1, IoCode::Injected, Mode::Crash});
    CHECK(!writeFileAtomic(crashing, target, "v3", &bak).ok());
    CHECK(crashing.crashed());
    CHECK(readAll(target) == "v2" && readAll(bak) == "v1");  // both intact
    CHECK(tempCount(dir) == 1);                              // complete v3 sits in the orphan temp, never promoted
    CHECK(removeOrphanTemps(*real, dir, [](std::string_view b) { return b == "config.json"; }) == 1);
    CHECK(tempCount(dir) == 0 && readAll(target) == "v2");
}

TEST_CASE("interrupted write: a replace that stops half way is rolled back from the backup") {
    TempDir t("atomic6");
    const fs::path dir = dirOf(t);
    const fs::path target = dir / "config.json", bak = dir / "config.json.bak";
    FaultFs fault;
    CHECK(writeFileAtomic(fault, target, "good", &bak).ok());
    fault.add({Op::Replace, 0, 1, IoCode::Injected, Mode::PartialReplace});
    const IoStatus st = writeFileAtomic(fault, target, "next", &bak);
    CHECK(!st.ok() && st.code == IoCode::ReplacePartial);
    CHECK(fileExists(target) && readAll(target) == "good");  // the previous copy was moved back
    CHECK(tempCount(dir) == 0);
}

TEST_CASE("transient failures are retried with back-off and then reported") {
    TempDir t("atomic7");
    const fs::path dir = dirOf(t);
    const fs::path target = dir / "config.json", bak = dir / "config.json.bak";
    FaultFs fault;
    CHECK(writeFileAtomic(fault, target, "a", &bak).ok());

    fault.add({Op::Replace, 0, 2, IoCode::SharingViolation});  // a scanner holds the file twice
    CHECK(writeFileAtomic(fault, target, "b", &bak).ok());
    CHECK(readAll(target) == "b" && fault.sleeps() == 2 && tempCount(dir) == 0);

    FaultFs stuck;
    stuck.add({Op::Replace, 0, -1, IoCode::SharingViolation});
    AtomicWriteOptions opts;
    opts.attempts = 3;
    const IoStatus st = writeFileAtomic(stuck, target, "c", &bak, opts);
    CHECK(!st.ok() && st.code == IoCode::SharingViolation);
    CHECK(stuck.count("replace") == 3 && stuck.sleeps() == 2);  // bounded: exactly `attempts` tries
    CHECK(readAll(target) == "b" && tempCount(dir) == 0);

    FaultFs hard;
    hard.add({Op::Replace, 0, -1, IoCode::Other});
    CHECK(!writeFileAtomic(hard, target, "d", &bak).ok());
    CHECK(hard.count("replace") == 1 && hard.sleeps() == 0);  // not transient: no retry
    CHECK(readAll(target) == "b" && tempCount(dir) == 0);
}

TEST_CASE("bounded reads, links and directories") {
    TempDir t("atomic8");
    const fs::path dir = dirOf(t);
    auto real = defaultFileSystem();
    writeAll(dir / "f", "12345");
    std::string out;
    CHECK(real->readFile(dir / "f", 5, out, false).ok() && out == "12345");
    CHECK(real->readFile(dir / "f", 4, out, false).code == IoCode::TooLarge && out.empty());
    CHECK(real->readFile(dir / "missing", 5, out, false).code == IoCode::NotFound);
    fs::create_directories(dir / "d");
    CHECK(real->readFile(dir / "d", 5, out, false).code == IoCode::NotRegularFile ||
          real->readFile(dir / "d", 5, out, false).code == IoCode::AccessDenied);
    CHECK(real->createDirectory(dir / "d").ok());                // existing directory is fine
    CHECK(real->createDirectory(dir / "f").code == IoCode::NotRegularFile);  // a file is not a directory
    CHECK(real->createDirectory(dir / "no" / "parent").code == IoCode::NotFound);  // only the last component is created
    FileStat st;
    CHECK(real->stat(dir / "f", st).ok() && st.exists && !st.directory && st.size == 5);
    CHECK(real->stat(dir / "nothing", st).ok() && !st.exists);
    std::vector<std::string> names;
    CHECK(real->listFiles(dir, 10, names).ok() && names == std::vector<std::string>{"f"});  // files only
    CHECK(real->listFiles(dir / "nothing", 10, names).code == IoCode::NotFound);
}

MOTCHI_TEST_MAIN()
