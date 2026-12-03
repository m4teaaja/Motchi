import json
import tempfile
import unittest
import zipfile
from pathlib import Path

from release.packaging.dependency_inventory import InventoryError, build_inventory
from release.packaging.collect_go_licenses import collect, module_zip_hash


class DependencyInventoryTests(unittest.TestCase):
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
        (root / "tests/security/standalone/native_tuf/CMakeLists.txt").write_text(
            "URL_HASH SHA256=" + "c" * 64 + "\n", encoding="utf-8")
        (root / "tests/security/standalone/native_tuf/state/CMakeLists.txt").write_text(
            "URL_HASH SHA256=" + "c" * 64 + "\n", encoding="utf-8")
        (root / "tests/security/release/tuf/testdata").mkdir(parents=True)
        (root / "tests/security/release/tuf/testdata/README.md").write_text(
            "source archive SHA-256 " + "d" * 64 + "; static libsodium.lib SHA-256 " + "e" * 64
            + "; upstream ISC license SHA-256 " + "f" * 64, encoding="utf-8")
        return temp, root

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
