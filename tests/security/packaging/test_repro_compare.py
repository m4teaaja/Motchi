import contextlib
import io
import json
import os
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from release.packaging import repro_compare


def build_pe(timestamp=0x11111111, checksum=0x22222222, debug_stamp=0x33333333,
             guid=b"G" * 16, age=1, pdb=b"build\\app.pdb", cert=b"CERTDATA", filler=0):
    """Return a minimal PE32 image: one section, one CodeView debug entry, one certificate after the section."""
    pdb_bytes = pdb + b"\0"
    data = bytearray(0x400)
    data[0:2] = b"MZ"
    struct.pack_into("<I", data, 0x3C, 0x40)
    data[0x40:0x44] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", data, 0x44, 0x14C, 1, timestamp, 0, 0, 224, 0x102)
    struct.pack_into("<H", data, 0x58, 0x10B)
    struct.pack_into("<I", data, 0x58 + 64, checksum)
    struct.pack_into("<I", data, 0x58 + 92, 16)
    struct.pack_into("<II", data, 0xB8 + 6 * 8, 0x1000, 28)        # debug directory: RVA, size
    struct.pack_into("<II", data, 0xB8 + 4 * 8, 0x400, len(cert))  # Authenticode table: file offset, size
    struct.pack_into("<8sIIII", data, 0x138, b".text", 0x200, 0x1000, 0x200, 0x200)
    struct.pack_into("<IIHHIIII", data, 0x200, 0, debug_stamp, 0, 0, 2,
                     24 + len(pdb_bytes), 0x1040, 0x240)
    data[0x240:0x244] = b"RSDS"
    data[0x244:0x254] = guid
    struct.pack_into("<I", data, 0x254, age)
    data[0x258:0x258 + len(pdb_bytes)] = pdb_bytes
    data[0x300] = filler
    return bytes(data) + cert


class ReproCompareTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.base = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def tree(self, name, files):
        root = self.base / name
        root.mkdir(parents=True, exist_ok=True)
        for relative, content in files.items():
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)
        return root

    def compare(self, first, second, output=None):
        args = ["--first", str(first), "--second", str(second)]
        if output is not None:
            args += ["--output", str(output)]
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = repro_compare.main(args)
        return code, out.getvalue(), err.getvalue()

    def changed_pe(self, **kwargs):
        first = self.tree("pe_a", {"bin/app.exe": build_pe()})
        second = self.tree("pe_b", {"bin/app.exe": build_pe(**kwargs)})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        document = json.loads(out)
        self.assertEqual(document["result"], "different")
        return document["changed"][0]["pe"]

    def assertParsed(self, pe, expected):
        self.assertEqual(pe, {"status": "parsed", "differing_bytes": expected})

    def test_identical_trees_exit_zero(self):
        first = self.tree("a", {"bin/app.exe": build_pe(), "readme.txt": b"hi"})
        second = self.tree("b", {"readme.txt": b"hi", "bin/app.exe": build_pe()})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 0)
        document = json.loads(out)
        self.assertEqual(document["result"], "identical")
        self.assertEqual(document["missing"], [])
        self.assertEqual(document["extra"], [])
        self.assertEqual(document["changed"], [])
        self.assertEqual(document["first_manifest_sha256"], document["second_manifest_sha256"])

    def test_missing_file_reported(self):
        first = self.tree("a", {"x.txt": b"x", "y.txt": b"y"})
        second = self.tree("b", {"x.txt": b"x"})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        document = json.loads(out)
        self.assertEqual(document["missing"], ["y.txt"])
        self.assertEqual(document["extra"], [])
        self.assertEqual(document["changed"], [])

    def test_extra_file_reported(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"x", "z/y.txt": b"y"})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        document = json.loads(out)
        self.assertEqual(document["missing"], [])
        self.assertEqual(document["extra"], ["z/y.txt"])

    def test_changed_non_pe_reported_without_pe_diagnosis(self):
        first = self.tree("a", {"x.txt": b"one"})
        second = self.tree("b", {"x.txt": b"two"})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        changed = json.loads(out)["changed"]
        self.assertEqual([item["path"] for item in changed], ["x.txt"])
        self.assertNotIn("pe", changed[0])

    def test_coff_timestamp_region_diagnosed(self):
        self.assertParsed(self.changed_pe(timestamp=0x44444444), {"coff_time_date_stamp": 4})

    def test_optional_header_checksum_region_diagnosed(self):
        self.assertParsed(self.changed_pe(checksum=0x55555555), {"optional_header_checksum": 4})

    def test_debug_directory_timestamp_region_diagnosed(self):
        self.assertParsed(self.changed_pe(debug_stamp=0x66666666), {"debug_directory_timestamp": 4})

    def test_codeview_guid_and_age_region_diagnosed(self):
        self.assertParsed(self.changed_pe(guid=b"H" + b"G" * 15, age=2), {"codeview_guid_age": 2})

    def test_codeview_pdb_path_region_diagnosed(self):
        self.assertParsed(self.changed_pe(pdb=b"build\\app.pdc"), {"codeview_pdb_path": 1})

    def test_authenticode_certificate_region_diagnosed(self):
        self.assertParsed(self.changed_pe(cert=b"CERTDATB"), {"authenticode_certificate_table": 1})

    def test_other_bytes_diagnosed(self):
        self.assertParsed(self.changed_pe(filler=1), {"other": 1})

    def test_several_regions_diagnosed_together(self):
        self.assertParsed(self.changed_pe(timestamp=0x44444444, filler=1),
                          {"coff_time_date_stamp": 4, "other": 1})

    def test_truncated_pe_is_unparseable_difference(self):
        first = self.tree("a", {"app.exe": build_pe()})
        second = self.tree("b", {"app.exe": build_pe()[:0x180]})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        pe = json.loads(out)["changed"][0]["pe"]
        self.assertEqual(pe["status"], "unparseable")
        self.assertEqual(list(pe["reasons"]), ["second"])

    def test_malformed_debug_size_is_unparseable(self):
        broken = bytearray(build_pe())
        struct.pack_into("<I", broken, 0xB8 + 6 * 8 + 4, 27)
        self.assertEqual(self.changed_pe_bytes(bytes(broken))["status"], "unparseable")
        self.assertIn("debug directory size malformed", self.changed_pe_bytes(bytes(broken))["reasons"]["second"])

    def test_certificate_outside_file_is_unparseable(self):
        broken = bytearray(build_pe())
        struct.pack_into("<I", broken, 0xB8 + 4 * 8 + 4, 0x10000)
        pe = self.changed_pe_bytes(bytes(broken))
        self.assertEqual(pe["status"], "unparseable")
        self.assertIn("outside file", pe["reasons"]["second"])

    def test_mz_without_pe_signature_is_unparseable(self):
        pe = self.changed_pe_bytes(b"MZ" + bytes(62))
        self.assertEqual(pe["status"], "unparseable")
        self.assertIn("missing PE signature", pe["reasons"]["second"])

    def changed_pe_bytes(self, data):
        first = self.tree("pe_a", {"app.exe": build_pe()})
        second = self.tree("pe_b", {"app.exe": data})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        return json.loads(out)["changed"][0]["pe"]

    def test_case_collision_refused(self):
        root = self.tree("case", {"Readme.txt": b"1"})
        (root / "readme.txt").write_bytes(b"2")
        if len(os.listdir(root)) < 2:
            self.skipTest("filesystem cannot hold names that differ only by case")
        other = self.tree("other", {"x.txt": b"x"})
        code, _, err = self.compare(root, other)
        self.assertEqual(code, 2)
        self.assertIn("differ only by case", err)

    def test_symlink_refused(self):
        first = self.tree("linked", {"real.txt": b"x"})
        try:
            os.symlink(first / "real.txt", first / "link.txt")
        except (OSError, NotImplementedError):
            self.skipTest("symbolic links are not permitted here")
        second = self.tree("plain", {"real.txt": b"x", "link.txt": b"x"})
        code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("symlink or reparse point refused", err)

    def test_same_directory_refused(self):
        root = self.tree("same", {"x.txt": b"x"})
        code, _, err = self.compare(root, root)
        self.assertEqual(code, 2)
        self.assertIn("non-nested", err)

    def test_nested_directory_refused(self):
        outer = self.tree("outer", {"x.txt": b"x", "inner/y.txt": b"y"})
        code, _, _ = self.compare(outer, outer / "inner")
        self.assertEqual(code, 2)
        code, _, _ = self.compare(outer / "inner", outer)
        self.assertEqual(code, 2)

    def test_missing_directory_refused(self):
        present = self.tree("present", {"x.txt": b"x"})
        code, _, err = self.compare(self.base / "absent", present)
        self.assertEqual(code, 2)
        self.assertIn("directory missing", err)

    def test_empty_directory_refused(self):
        empty = self.base / "empty"
        empty.mkdir()
        present = self.tree("present", {"x.txt": b"x"})
        code, _, err = self.compare(empty, present)
        self.assertEqual(code, 2)
        self.assertIn("directory is empty", err)

    def test_output_inside_either_input_refused(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"y"})
        for target in (first / "report.json", second / "report.json"):
            code, _, err = self.compare(first, second, output=target)
            self.assertEqual(code, 2)
            self.assertIn("--output must lie outside", err)
            self.assertFalse(target.exists())

    def test_file_count_limit_refused(self):
        first = self.tree("a", {"one.txt": b"1", "two.txt": b"2"})
        second = self.tree("b", {"one.txt": b"1"})
        with mock.patch.object(repro_compare, "MAX_FILES", 1):
            code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("more than 1 files", err)

    def test_file_size_limit_refused(self):
        first = self.tree("a", {"big.bin": b"12345"})
        second = self.tree("b", {"big.bin": b"1234"})
        with mock.patch.object(repro_compare, "MAX_FILE_BYTES", 4):
            code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("refused", err)

    def test_output_is_deterministic_and_relative(self):
        files_a = {"bin/app.exe": build_pe(), "a.txt": b"a", "deep/er/c.txt": b"c"}
        first = self.tree("a", files_a)
        second = self.tree("b", {"x.txt": b"one", "bin/app.exe": build_pe(timestamp=0x44444444)})
        # Same content created in the opposite order must give the same bytes.
        reversed_first = self.base / "a_reversed"
        reversed_first.mkdir()
        for relative in reversed(list(files_a)):
            path = reversed_first / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(files_a[relative])
        outputs = []
        for index, directory in enumerate((first, first, reversed_first)):
            target = self.base / f"report_{index}.json"
            code, _, _ = self.compare(directory, second, output=target)
            self.assertEqual(code, 1)
            outputs.append(target.read_bytes())
        self.assertEqual(outputs[0], outputs[1])
        self.assertEqual(outputs[0], outputs[2])
        text = outputs[0].decode("utf-8")
        document = json.loads(text)
        self.assertEqual(text, json.dumps(document, indent=2, sort_keys=True) + "\n")
        self.assertEqual(document["schema"], 1)
        self.assertIn("not a signed attestation", document["scope"])
        self.assertEqual(document["extra"], ["x.txt"])
        self.assertEqual(document["missing"], ["a.txt", "deep/er/c.txt"])

    def test_output_contains_no_absolute_paths(self):
        first = self.tree("a", {"bin/app.exe": build_pe(), "x.txt": b"x"})
        second = self.tree("b", {"bin/app.exe": build_pe(timestamp=0x44444444), "x.txt": b"y"})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        self.assertNotIn(self.temp.name, out)
        self.assertNotIn(json.dumps(str(self.base.resolve()))[1:-1], out)
        for value in self.iter_strings(json.loads(out)):
            self.assertFalse(os.path.isabs(value), value)

    def iter_strings(self, node):
        if isinstance(node, dict):
            for value in node.values():
                yield from self.iter_strings(value)
        elif isinstance(node, list):
            for value in node:
                yield from self.iter_strings(value)
        elif isinstance(node, str):
            yield node


if __name__ == "__main__":
    unittest.main()
