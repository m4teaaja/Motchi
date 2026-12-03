import json
import tempfile
import unittest
from pathlib import Path

from release.packaging.dependency_inventory import InventoryError, build_inventory


class DependencyInventoryTests(unittest.TestCase):
    def fixture(self):
        temp = tempfile.TemporaryDirectory()
        root = Path(temp.name)
        (root / "build/ci/foundation").mkdir(parents=True)
        (root / "build/toolchains").mkdir(parents=True)
        (root / "module").mkdir()
        (root / "build/ci/foundation/go-modules.txt").write_text("module\n", encoding="utf-8")
        (root / "module/go.mod").write_text("module example/module\n\ngo 1.27.0\n\nrequire example.org/lib v1.2.3\n", encoding="utf-8")
        (root / "module/go.sum").write_text("example.org/lib v1.2.3 h1:abc=\n", encoding="utf-8")
        (root / "build/toolchains/toolchain-lock.json").write_text(
            json.dumps({"schema": 1, "tools": {"tool": {"version": "1.0", "sha256": "a" * 64}}}),
            encoding="utf-8")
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


if __name__ == "__main__":
    unittest.main()
