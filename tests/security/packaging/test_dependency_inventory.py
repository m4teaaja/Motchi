import copy
import json
import tempfile
import unittest
import zipfile
from pathlib import Path

from release.packaging.dependency_inventory import InventoryError, build_inventory
from release.packaging.collect_go_licenses import collect, module_zip_hash


NATIVE_QA_LOCK = {
    "libsodium": {
        "version": "1.0.22",
        "archive": "https://download.libsodium.org/libsodium/releases/libsodium-1.0.22-msvc.zip",
        "archive_sha256": "9" * 64,
        "static_library_sha256": "e" * 64,
        "license": "ISC",
    },
    "nlohmann_json": {
        "version": "3.12.0",
        "archive": "https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz",
        "archive_sha256": "c" * 64,
    },
}


class DependencyInventoryTests(unittest.TestCase):
    NATIVE_TUF = "tests/security/standalone/native_tuf/CMakeLists.txt"
    NATIVE_TUF_STATE = "tests/security/standalone/native_tuf/state/CMakeLists.txt"
    NATIVE_QA_CMAKE = "client/provisioner/native-qa/CMakeLists.txt"
    README = "tests/security/release/tuf/testdata/README.md"

    def write_text(self, root, relative, text):
        (root / relative).parent.mkdir(parents=True, exist_ok=True)
        (root / relative).write_text(text, encoding="utf-8")

    def replace_in(self, root, relative, old, new):
        path = root / relative
        text = path.read_text(encoding="utf-8")
        self.assertIn(old, text)
        path.write_text(text.replace(old, new, 1), encoding="utf-8")

    def write_native_qa_lock(self, root, lock):
        (root / "client/provisioner/native-qa").mkdir(parents=True, exist_ok=True)
        (root / "client/provisioner/native-qa/dependency-lock.json").write_text(
            json.dumps(lock), encoding="utf-8")

    def fixture(self):
        temp = tempfile.TemporaryDirectory()
        root = Path(temp.name)
        (root / "build/ci/foundation").mkdir(parents=True)
        (root / "build/toolchains").mkdir(parents=True)
        (root / "module").mkdir()
        (root / "build/ci/foundation/go-modules.txt").write_text("module\n", encoding="utf-8")
        (root / "module/go.mod").write_text("module example/module\n\ngo 1.27.0\n\nrequire example.org/lib v1.2.3\n", encoding="utf-8")
        (root / "module/go.sum").write_text("example.org/lib v1.2.3 h1:" + "A" * 43 + "=\n", encoding="utf-8")
        (root / "build/toolchains/toolchain-lock.json").write_text(
            json.dumps({"schema": 1, "tools": {"tool": {"version": "1.0", "sha256": "a" * 64}}}),
            encoding="utf-8")
        (root / ".github/workflows").mkdir(parents=True)
        (root / ".github/workflows/ci.yml").write_text(
            "uses: actions/checkout@" + "b" * 40 + " # v1.0\n", encoding="utf-8")
        (root / "tests/security/standalone/native_tuf/state").mkdir(parents=True)
        for relative in (self.NATIVE_TUF, self.NATIVE_TUF_STATE):
            (root / relative).write_text(
                "FetchContent_Declare(nlohmann_json\n"
                "    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz\n"
                "    URL_HASH SHA256=" + "c" * 64 + "\n"
                "    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)\n", encoding="utf-8")
        (root / "tests/security/release/tuf/testdata").mkdir(parents=True)
        (root / "tests/security/release/tuf/testdata/README.md").write_text(
            "source archive SHA-256 " + "d" * 64 + "; static libsodium.lib SHA-256 " + "e" * 64
            + "; upstream ISC license SHA-256 " + "f" * 64, encoding="utf-8")
        (root / "client/provisioner/native-qa").mkdir(parents=True)
        (root / "client/provisioner/native-qa/CMakeLists.txt").write_text(
            'file(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependency-lock.json" dependency_lock)\n',
            encoding="utf-8")
        self.write_native_qa_lock(root, NATIVE_QA_LOCK)
        return temp, root

    def test_native_qa_lock_missing_is_rejected(self):
        temp, root = self.fixture()
        with temp:
            (root / "client/provisioner/native-qa/dependency-lock.json").unlink()
            with self.assertRaisesRegex(InventoryError, "required pinned input missing"):
                build_inventory(root)

    def test_native_qa_malformed_hash_is_rejected(self):
        temp, root = self.fixture()
        with temp:
            lock = copy.deepcopy(NATIVE_QA_LOCK)
            lock["libsodium"]["static_library_sha256"] = "not-a-sha256"
            self.write_native_qa_lock(root, lock)
            with self.assertRaisesRegex(InventoryError, "malformed native QA pin"):
                build_inventory(root)

    def test_native_qa_disagreeing_hash_is_rejected(self):
        temp, root = self.fixture()
        with temp:
            # Same source archive digest as the test-only comparator: static libraries must agree.
            lock = copy.deepcopy(NATIVE_QA_LOCK)
            lock["libsodium"]["archive_sha256"] = "d" * 64
            lock["libsodium"]["static_library_sha256"] = "f" * 64
            self.write_native_qa_lock(root, lock)
            with self.assertRaisesRegex(InventoryError, "disagrees with tracked pin"):
                build_inventory(root)
            lock = copy.deepcopy(NATIVE_QA_LOCK)
            lock["nlohmann_json"]["archive_sha256"] = "a" * 64
            self.write_native_qa_lock(root, lock)
            with self.assertRaisesRegex(InventoryError, "disagrees with tracked pin"):
                build_inventory(root)

    def test_native_qa_different_archive_builds_are_recorded(self):
        temp, root = self.fixture()
        with temp:
            # Different source archive digest: different builds of 1.0.22, so the static libraries are not compared.
            lock = copy.deepcopy(NATIVE_QA_LOCK)
            lock["libsodium"]["static_library_sha256"] = "f" * 64
            self.write_native_qa_lock(root, lock)
            document = build_inventory(root)
            sodium = {item["name"]: item for item in document["native_qa_helper_inputs"]}["libsodium"]
            self.assertEqual(sodium["archive_sha256"], "9" * 64)
            self.assertEqual(sodium["static_library_sha256"], "f" * 64)
            self.assertEqual(sodium["static_library_pin_check"], "NOT_COMPARED_DIFFERENT_BUILD")
            self.assertEqual(document["status"], "PASS_WITH_GAPS")
            self.assertTrue(any("different builds of libsodium 1.0.22" in gap for gap in document["gaps"]))

    def test_native_qa_version_mismatch_is_rejected(self):
        temp, root = self.fixture()
        with temp:
            lock = copy.deepcopy(NATIVE_QA_LOCK)
            lock["nlohmann_json"]["version"] = "3.11.3"
            self.write_native_qa_lock(root, lock)
            with self.assertRaisesRegex(InventoryError, "version mismatch"):
                build_inventory(root)

    def test_native_qa_helper_is_recorded_as_consumer(self):
        temp, root = self.fixture()
        with temp:
            document = build_inventory(root)
            helper = {item["name"]: item for item in document["native_qa_helper_inputs"]}
            sodium = helper["libsodium"]
            self.assertEqual(sodium["version"], "1.0.22")
            self.assertEqual(sodium["archive_sha256"], "9" * 64)
            self.assertEqual(sodium["static_library_sha256"], "e" * 64)
            self.assertIn("native QA helper", sodium["consumer"])
            self.assertIn("client/provisioner/native-qa/dependency-lock.json", sodium["source_evidence"])
            self.assertEqual(sodium["license"]["name"], "ISC")
            nlohmann = helper["nlohmann/json"]
            self.assertEqual(nlohmann["version"], "3.12.0")
            self.assertEqual(nlohmann["archive_sha256"], "c" * 64)
            self.assertEqual(nlohmann["license"]["name"], "NOT_RECORDED_IN_TRACKED_FILE")
            self.assertTrue(any("nlohmann/json license" in gap for gap in document["gaps"]))
            self.assertEqual(document["status"], "PASS_WITH_GAPS")

    def test_test_only_entries_do_not_claim_native_qa_consumer(self):
        temp, root = self.fixture()
        with temp:
            for item in build_inventory(root)["native_test_inputs"]:
                self.assertNotIn("consumers", item)

    def test_native_qa_archive_urls_must_be_https_and_expected_file(self):
        for key, bad in (
                ("libsodium", "http://download.libsodium.org/libsodium/releases/libsodium-1.0.22-msvc.zip"),
                ("libsodium", "https://download.libsodium.org/libsodium/releases/other.zip"),
                ("nlohmann_json", "https://github.com/nlohmann/json/releases/download/v3.12.0/other.tar.xz"),
                ("nlohmann_json", "not a url")):
            temp, root = self.fixture()
            with temp:
                lock = copy.deepcopy(NATIVE_QA_LOCK)
                lock[key]["archive"] = bad
                self.write_native_qa_lock(root, lock)
                with self.assertRaisesRegex(InventoryError, "malformed native QA pin"):
                    build_inventory(root)

    def test_readme_pins_must_be_present_on_different_build_path(self):
        # The fixture's lock archive differs from the README source archive, so these exercise the different-build path.
        for old, new in (
                ("static libsodium.lib SHA-256 " + "e" * 64, "static libsodium.lib SHA-256 xyz"),
                ("upstream ISC license SHA-256 " + "f" * 64, "upstream ISC license SHA-256 " + "f" * 63),
                ("source archive SHA-256 " + "d" * 64, "source archive SHA-256 " + "d" * 63)):
            temp, root = self.fixture()
            with temp:
                self.replace_in(root, self.README, old, new)
                with self.assertRaisesRegex(InventoryError, "tracked libsodium 1.0.22 pins missing or malformed"):
                    build_inventory(root)

    def test_lock_read_inside_bracket_argument_is_rejected(self):
        temp, root = self.fixture()
        with temp:
            self.write_text(root, self.NATIVE_QA_CMAKE,
                            'message([=[\nfile(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependency-lock.json" x)\n]=])\n')
            with self.assertRaisesRegex(InventoryError, "no active read"):
                build_inventory(root)

    def test_declare_inside_multiline_string_is_not_a_pin(self):
        temp, root = self.fixture()
        with temp:
            text = (root / self.NATIVE_TUF).read_text(encoding="utf-8")
            self.write_text(root, self.NATIVE_TUF, 'message("\n' + text + '")\n')
            with self.assertRaisesRegex(InventoryError, "FetchContent_Declare block missing"):
                build_inventory(root)

    def test_overlong_readme_digest_is_rejected(self):
        for digest in ("d", "e", "f"):
            temp, root = self.fixture()
            with temp, self.subTest(digest=digest):
                self.replace_in(root, self.README, digest * 64, digest * 65)
                with self.assertRaisesRegex(InventoryError, "missing or malformed"):
                    build_inventory(root)

    def test_archive_url_with_invalid_host_is_rejected(self):
        for host in ("bad host", "user@download.libsodium.org", "-bad.example"):
            temp, root = self.fixture()
            with temp, self.subTest(host=host):
                lock = copy.deepcopy(NATIVE_QA_LOCK)
                lock["libsodium"]["archive"] = "https://" + host + "/libsodium-1.0.22-msvc.zip"
                self.write_native_qa_lock(root, lock)
                with self.assertRaisesRegex(InventoryError, "malformed native QA pin"):
                    build_inventory(root)

    def test_commented_native_qa_lock_read_is_rejected(self):
        temp, root = self.fixture()
        with temp:
            self.write_text(root, self.NATIVE_QA_CMAKE,
                            '# file(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependency-lock.json" dependency_lock)\n')
            with self.assertRaisesRegex(InventoryError, "no active read"):
                build_inventory(root)

    def test_bracket_commented_native_qa_lock_read_is_rejected(self):
        temp, root = self.fixture()
        with temp:
            self.write_text(root, self.NATIVE_QA_CMAKE,
                            '#[[\nfile(READ "${CMAKE_CURRENT_SOURCE_DIR}/dependency-lock.json" dependency_lock)\n]]\n')
            with self.assertRaisesRegex(InventoryError, "no active read"):
                build_inventory(root)

    def test_overlong_url_hash_is_rejected(self):
        temp, root = self.fixture()
        with temp:
            self.replace_in(root, self.NATIVE_TUF, "SHA256=" + "c" * 64, "SHA256=" + "c" * 65)
            with self.assertRaisesRegex(InventoryError, "malformed tracked URL_HASH"):
                build_inventory(root)

    def test_url_and_url_hash_must_come_from_same_fetch_block(self):
        temp, root = self.fixture()
        with temp:
            self.write_text(root, self.NATIVE_TUF,
                            "FetchContent_Declare(nlohmann_json\n"
                            "    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz)\n"
                            "FetchContent_Declare(other_dependency\n"
                            "    URL_HASH SHA256=" + "c" * 64 + ")\n")
            with self.assertRaisesRegex(InventoryError, "missing or duplicated"):
                build_inventory(root)

    def test_commented_url_hash_is_not_a_pin(self):
        temp, root = self.fixture()
        with temp:
            self.write_text(root, self.NATIVE_TUF,
                            "FetchContent_Declare(nlohmann_json\n"
                            "    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz\n"
                            "    # URL_HASH SHA256=" + "c" * 64 + "\n"
                            "    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)\n")
            with self.assertRaisesRegex(InventoryError, "missing or duplicated"):
                build_inventory(root)

    def test_inventory_is_deterministic(self):
        temp, root = self.fixture()
        with temp:
            first = json.dumps(build_inventory(root), sort_keys=True)
            second = json.dumps(build_inventory(root), sort_keys=True)
            self.assertEqual(first, second)
            self.assertEqual(json.loads(first)["status"], "PASS_WITH_GAPS")

    def test_rejects_unlocked_module(self):
        temp, root = self.fixture()
        with temp:
            (root / "module/go.sum").write_text("", encoding="utf-8")
            with self.assertRaisesRegex(InventoryError, "missing go.sum checksum"):
                build_inventory(root)

    def test_rejects_missing_module_input(self):
        temp, root = self.fixture()
        with temp:
            (root / "module/go.sum").unlink()
            with self.assertRaisesRegex(InventoryError, "required pinned input missing"):
                build_inventory(root)

    def test_rejects_malformed_checksum_text(self):
        temp, root = self.fixture()
        with temp:
            (root / "module/go.sum").write_text("example.org/lib v1.2.3 h1:not-a-valid-checksum\n", encoding="utf-8")
            with self.assertRaisesRegex(InventoryError, "malformed go.sum checksum"):
                build_inventory(root)

    def test_missing_and_out_of_tree_replacements_are_blocked(self):
        for replacement in ("../missing", str(Path(tempfile.gettempdir()).resolve())):
            temp, root = self.fixture()
            with temp:
                mod = root / "module/go.mod"
                mod.write_text(mod.read_text(encoding="utf-8") + f"\nreplace example.org/lib => {replacement}\n", encoding="utf-8")
                dependency = build_inventory(root)["go_modules"][0]["dependencies"][0]
                self.assertEqual(dependency["provenance_status"], "BLOCKED_LOCAL_TARGET_UNRESOLVED")
                self.assertEqual(dependency["license"], "UNKNOWN")

    def test_copies_license_only_after_archive_hash_matches_go_sum(self):
        temp, root = self.fixture()
        with temp:
            module_name, version = "example.org/lib", "v1.2.3"
            cache = root / "module-cache"
            archive_path = cache / "cache/download/example.org/lib/@v/v1.2.3.zip"
            archive_path.parent.mkdir(parents=True)
            with zipfile.ZipFile(archive_path, "w") as archive:
                archive.writestr("example.org/lib@v1.2.3/LICENSE", b"SPDX-License-Identifier: MIT\nLicense text\n")
                archive.writestr("example.org/lib@v1.2.3/NOTICE", b"Notice text without an identifier\n")
            with zipfile.ZipFile(archive_path) as archive:
                checksum = module_zip_hash(archive)
            (root / "module/go.sum").write_text(f"{module_name} {version} {checksum}\n", encoding="utf-8")
            manifest = collect(root, cache)
            record = manifest["modules"][0]
            self.assertEqual(record["status"], "PASS_VERIFIED_LICENSE_COPIED")
            identifiers = {Path(item["original_path"]).name: item["spdx_license_declaration"]
                           for item in record["license_files"]}
            self.assertEqual(identifiers, {"LICENSE": "MIT", "NOTICE": None})
            copied = root / next(item["destination"] for item in record["license_files"]
                                 if Path(item["original_path"]).name == "LICENSE")
            self.assertEqual(copied.read_bytes(), b"SPDX-License-Identifier: MIT\nLicense text\n")
            (root / "release/packaging").mkdir(parents=True, exist_ok=True)
            (root / "release/packaging/go-license-notices.json").write_text(
                json.dumps(manifest), encoding="utf-8")
            self.assertEqual(build_inventory(root)["go_license_notices"]["verified_module_count"], 1)

    def test_archive_hash_mismatch_never_copies_license(self):
        temp, root = self.fixture()
        with temp:
            cache = root / "module-cache"
            archive_path = cache / "cache/download/example.org/lib/@v/v1.2.3.zip"
            archive_path.parent.mkdir(parents=True)
            with zipfile.ZipFile(archive_path, "w") as archive:
                archive.writestr("example.org/lib@v1.2.3/LICENSE", b"License text\n")
            manifest = collect(root, cache)
            record = manifest["modules"][0]
            self.assertEqual(record["reason"], "local module archive hash does not match go.sum")
            self.assertEqual(record["license_files"], [])

    def test_missing_local_archive_is_blocked_without_fetch(self):
        temp, root = self.fixture()
        with temp:
            manifest = collect(root, root / "empty-cache")
            self.assertEqual(manifest["blocked_module_count"], 1)
            self.assertEqual(manifest["modules"][0]["reason"], "local module archive not found")


if __name__ == "__main__":
    unittest.main()
