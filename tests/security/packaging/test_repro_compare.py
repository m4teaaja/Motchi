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

    def compare(self, first, second, output=None, inventory=None):
        if inventory is None:
            inventory = self.base / f"inventory-{len(list(self.base.glob('inventory-*.txt')))}.txt"
            files = sorted(path.relative_to(first).as_posix() for path in first.rglob("*") if path.is_file())
            inventory.write_text("".join(f"{path}\n" for path in files), encoding="utf-8")
        args = ["--first", str(first), "--second", str(second)]
        args += ["--inventory", str(inventory)]
        if output is not None:
            args += ["--output", str(output)]
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(repro_compare, "CANONICAL_INVENTORY", inventory):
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

    def committed_inventory_tree(self, name, omitted=None, extra=False):
        inventory = repro_compare.REPOSITORY_INVENTORY
        paths = inventory.read_text(encoding="utf-8").splitlines()
        files = {path: b"fixture" for path in paths if path != omitted}
        if extra:
            files["unexpected.txt"] = b"extra"
        return self.tree(name, files)

    def test_committed_inventory_detects_file_missing_from_both_trees(self):
        omitted = "lib/motchi_startup_shell.lib"
        first = self.committed_inventory_tree("missing_both_a", omitted=omitted)
        second = self.committed_inventory_tree("missing_both_b", omitted=omitted)
        code, out, err = self.compare(first, second, inventory=repro_compare.REPOSITORY_INVENTORY)
        self.assertEqual((code, out), (2, ""))
        self.assertIn(f"missing=['{omitted}']", err)

    def test_committed_inventory_detects_extra_file_in_both_trees(self):
        first = self.committed_inventory_tree("extra_both_a", extra=True)
        second = self.committed_inventory_tree("extra_both_b", extra=True)
        code, out, err = self.compare(first, second, inventory=repro_compare.REPOSITORY_INVENTORY)
        self.assertEqual((code, out), (2, ""))
        self.assertIn("extra=['unexpected.txt']", err)

    def test_symbol_file_in_distribution_tree_is_refused(self):
        for index, name in enumerate(("bin/app.pdb", "bin/APP.PDB")):
            with self.subTest(name=name):
                first = self.tree(f"sym_a_{index}", {"bin/app.exe": build_pe(), name: b"symbols"})
                second = self.tree(f"sym_b_{index}", {"bin/app.exe": build_pe(), name: b"symbols"})
                code, out, err = self.compare(first, second)
                self.assertEqual((code, out), (2, ""))
                self.assertIn("symbol file in distribution tree", err)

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
        code, out, err = self.compare(first, second)
        self.assertEqual((code, out), (2, ""))
        self.assertIn("second file set differs from expected ship inventory", err)

    def test_extra_file_reported(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"x", "z/y.txt": b"y"})
        code, out, err = self.compare(first, second)
        self.assertEqual((code, out), (2, ""))
        self.assertIn("second file set differs from expected ship inventory", err)

    def test_empty_inventory_refused(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"x"})
        inventory = self.base / "empty-inventory.txt"
        inventory.write_bytes(b"")
        code, out, err = self.compare(first, second, inventory=inventory)
        self.assertEqual((code, out), (2, ""))
        self.assertIn("expected ship inventory is empty", err)

    def test_inventory_argument_is_required(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"x"})
        with self.assertRaises(SystemExit) as caught:
            repro_compare.main(["--first", str(first), "--second", str(second)])
        self.assertEqual(caught.exception.code, 2)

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
        inventory = self.base / "case-inventory.txt"
        inventory.write_text("Readme.txt\n", encoding="utf-8")
        code, _, err = self.compare(root, other, inventory=inventory)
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
        inventory = self.base / "expected.txt"
        inventory.write_text("x.txt\n", encoding="utf-8")
        code, _, err = self.compare(empty, present, inventory=inventory)
        self.assertEqual(code, 2)
        self.assertIn("directory has no files", err)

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
        self.assertIn("more than 1 files or directories", err)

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
        second = self.tree("b", {"a.txt": b"b", "bin/app.exe": build_pe(timestamp=0x44444444), "deep/er/c.txt": b"c"})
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
        # The inventory makes unequal file sets a refusal, so a report only ever lists changed files.
        self.assertEqual((document["extra"], document["missing"]), ([], []))
        self.assertEqual([item["path"] for item in document["changed"]], ["a.txt", "bin/app.exe"])

    def test_output_contains_no_absolute_paths(self):
        first = self.tree("a", {"bin/app.exe": build_pe(), "x.txt": b"x"})
        second = self.tree("b", {"bin/app.exe": build_pe(timestamp=0x44444444), "x.txt": b"y"})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        self.assertNotIn(self.temp.name, out)
        self.assertNotIn(json.dumps(str(self.base.resolve()))[1:-1], out)
        for value in self.iter_strings(json.loads(out)):
            self.assertFalse(os.path.isabs(value), value)

    # Blocker 1: directories are part of the manifest; alternate data streams are refused.

    def test_renamed_empty_directory_is_a_difference(self):
        first = self.tree("a", {"x.txt": b"x"})
        (first / "old").mkdir()
        second = self.tree("b", {"x.txt": b"x"})
        (second / "new").mkdir()
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        document = json.loads(out)
        self.assertEqual(document["result"], "different")
        self.assertEqual(document["missing"], ["old/"])
        self.assertEqual(document["extra"], ["new/"])

    def test_added_empty_directory_is_a_difference(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"x"})
        (second / "empty").mkdir()
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        self.assertEqual(json.loads(out)["extra"], ["empty/"])

    @unittest.skipUnless(os.name == "nt", "NTFS alternate data streams exist only on Windows")
    def test_alternate_data_stream_refused(self):
        first = self.tree("a", {"x.txt": b"x"})
        try:
            with open(first / "x.txt:note", "wb") as handle:
                handle.write(b"hidden")
        except OSError:
            self.skipTest("cannot create an alternate data stream here")
        second = self.tree("b", {"x.txt": b"x"})
        code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("alternate data stream refused", err)

    @unittest.skipUnless(os.name == "nt", "NTFS alternate data streams exist only on Windows")
    def test_directory_alternate_data_stream_refused(self):
        first = self.tree("a", {"bin/x.txt": b"x"})
        try:
            with open(first / "bin:note", "wb") as handle:
                handle.write(b"hidden")
        except OSError:
            self.skipTest("cannot create an alternate data stream on a directory here")
        second = self.tree("b", {"bin/x.txt": b"x"})
        code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("alternate data stream refused: bin", err)

    @unittest.skipUnless(os.name == "nt", "NTFS alternate data streams exist only on Windows")
    def test_alternate_data_stream_on_input_root_refused(self):
        for side in ("first", "second"):
            with self.subTest(side=side):
                first = self.tree(f"a_{side}", {"x.txt": b"x"})
                second = self.tree(f"b_{side}", {"x.txt": b"x"})
                target = first if side == "first" else second
                try:
                    with open(str(target) + ":note", "wb") as handle:
                        handle.write(b"hidden")
                except OSError:
                    self.skipTest("cannot create an alternate data stream on an input root here")
                code, _, err = self.compare(first, second)
                self.assertEqual(code, 2)
                self.assertIn("alternate data stream refused: input root", err)

    def test_stream_enumeration_failure_fails_closed(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"x"})
        with mock.patch.object(repro_compare, "stream_names", side_effect=OSError(5, "denied")):
            code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("cannot enumerate alternate data streams", err)

    # Blocker 2: links in ancestors, and changes while the trees are read.

    def test_symlinked_ancestor_of_input_refused(self):
        real = self.tree("real", {"a/x.txt": b"x"})
        link = self.base / "link"
        if os.name == "nt":
            # A junction needs no special privilege; mklink is the only creator for it.
            import subprocess
            done = subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(real)],
                                  capture_output=True, check=False)
            if done.returncode != 0:
                self.skipTest("cannot create a junction here")
        else:
            try:
                os.symlink(real, link, target_is_directory=True)
            except (OSError, NotImplementedError):
                self.skipTest("directory symbolic links are not permitted here")
        other = self.tree("other", {"x.txt": b"x"})
        code, _, err = self.compare(link / "a", other)
        self.assertEqual(code, 2)
        self.assertIn("symlink or reparse point in input path", err)

    def test_file_grown_before_hashing_refused(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"x"})
        original = repro_compare.hash_file

        def grow_then_hash(full, rel, expected):
            with open(full, "ab") as handle:
                handle.write(b"more")
            return original(full, rel, expected)

        with mock.patch.object(repro_compare, "hash_file", side_effect=grow_then_hash):
            code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("changed during comparison", err)

    def test_file_changed_after_hashing_refused_by_final_recheck(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"x"})
        original = repro_compare.hash_file

        def hash_then_grow(full, rel, expected):
            result = original(full, rel, expected)
            with open(full, "ab") as handle:
                handle.write(b"more")
            return result

        with mock.patch.object(repro_compare, "hash_file", side_effect=hash_then_grow):
            code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("changed during comparison", err)

    # Blocker 3: the output is created exclusively and never truncates an existing file.

    def test_output_hard_link_to_input_refused(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"y"})
        target = self.base / "linked_report.json"
        try:
            os.link(first / "x.txt", target)
        except (OSError, NotImplementedError):
            self.skipTest("hard links are not supported here")
        code, _, err = self.compare(first, second, output=target)
        self.assertEqual(code, 2)
        self.assertIn("already exists", err)
        self.assertEqual((first / "x.txt").read_bytes(), b"x")

    def test_existing_output_refused_and_untouched(self):
        first = self.tree("a", {"x.txt": b"x"})
        second = self.tree("b", {"x.txt": b"y"})
        target = self.base / "report.json"
        target.write_text("keep", encoding="utf-8")
        code, _, err = self.compare(first, second, output=target)
        self.assertEqual(code, 2)
        self.assertIn("already exists", err)
        self.assertEqual(target.read_text(encoding="utf-8"), "keep")

    # Blocker 4: hostile PE input never crashes, stalls or hides a difference.

    def test_file_shrinking_during_pe_diagnosis_refused(self):
        first = self.tree("pe_a", {"app.exe": build_pe()})
        second = self.tree("pe_b", {"app.exe": build_pe(timestamp=0x44444444)})
        original = repro_compare.pe_regions

        def parse_then_shrink(path):
            regions = original(path)
            if path.parent.name == "pe_b":
                path.write_bytes(path.read_bytes()[:0x200])
            return regions

        with mock.patch.object(repro_compare, "pe_regions", side_effect=parse_then_shrink):
            code, _, err = self.compare(first, second)
        self.assertEqual(code, 2)
        self.assertIn("changed during comparison", err)

    def test_too_many_debug_entries_is_unparseable(self):
        broken = bytearray(build_pe())
        struct.pack_into("<I", broken, 0xB8 + 6 * 8 + 4, 28 * (repro_compare.MAX_DEBUG_ENTRIES + 1))
        pe = self.changed_pe_bytes(bytes(broken))
        self.assertEqual(pe["status"], "unparseable")
        self.assertIn("debug directory size malformed", pe["reasons"]["second"])

    def test_region_cap_is_enforced(self):
        with mock.patch.object(repro_compare, "MAX_REGIONS", 1):
            pe = self.changed_pe(timestamp=0x44444444)
        self.assertEqual(pe["status"], "unparseable")
        self.assertIn("too many named regions", pe["reasons"]["first"])

    def test_large_differing_tail_is_counted_in_chunks(self):
        size = 2 * repro_compare.CHUNK_BYTES + 7
        first = self.tree("pe_a", {"app.exe": build_pe() + bytes(size)})
        second = self.tree("pe_b", {"app.exe": build_pe() + b"\x01" * size})
        code, out, _ = self.compare(first, second)
        self.assertEqual(code, 1)
        self.assertParsed(json.loads(out)["changed"][0]["pe"], {"other": size})

    def test_length_difference_counted_as_differing_bytes(self):
        self.assertParsed(self.changed_pe_bytes(build_pe() + b"extra"), {"other": 5})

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
