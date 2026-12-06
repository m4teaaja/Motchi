import json
import os
import struct
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

from release.packaging import symbol_archive


def build_pe(guid=b"G" * 16, age=1, record_size=32, pdb_path=b"app.pdb\0"):
    data = bytearray(0x300)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 0x3C, 0x40)
    data[0x40:0x44] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", data, 0x44, 0x14C, 1, 0, 0, 0, 224, 0x102)
    struct.pack_into("<H", data, 0x58, 0x10B)
    struct.pack_into("<I", data, 0x58 + 92, 16)
    struct.pack_into("<II", data, 0xB8 + 6 * 8, 0x1000, 28)
    struct.pack_into("<8sIIII", data, 0x138, b".text", 0x200, 0x1000, 0x200, 0x200)
    struct.pack_into("<IIHHIIII", data, 0x200, 0, 0, 0, 0, 2, record_size, 0x1040, 0x240)
    data[0x240:0x244] = b"RSDS"
    data[0x244:0x254] = guid
    struct.pack_into("<I", data, 0x254, age)
    data[0x258:0x258 + len(pdb_path)] = pdb_path
    return bytes(data)


def build_pdb(guid=b"G" * 16, age=1):
    page_size = 512
    pages = bytearray(page_size * 4)
    pages[:32] = symbol_archive.MSF7_MAGIC
    struct.pack_into("<IIIIII", pages, 32, page_size, 0, 4, 16, 0, 3)
    # Stream directory in page 1: two streams, nil stream 0 and 28-byte info stream 1.
    struct.pack_into("<III", pages, page_size, 2, 0xFFFFFFFF, 28)
    struct.pack_into("<I", pages, page_size + 12, 2)
    struct.pack_into("<III", pages, page_size * 2, 20000404, 0, age)
    pages[page_size * 2 + 12:page_size * 2 + 28] = guid
    # Block map at page 3 points to the directory page at page 1.
    struct.pack_into("<I", pages, page_size * 3, 1)
    return bytes(pages)


class SymbolArchiveTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.ship = self.root / "ship"
        self.symbols = self.root / "symbols"
        self.archive_dir = self.root / "archive-output"
        self.ship.mkdir()
        self.symbols.mkdir()
        self.archive_dir.mkdir()
        self.image = self.ship / "app.exe"
        self.pdb = self.symbols / "app.pdb"
        self.image.write_bytes(build_pe())
        self.pdb.write_bytes(build_pdb())

    def tearDown(self):
        self.temp.cleanup()

    def test_directory_identity_overlap_detects_alias_and_nested_tree(self):
        common = (1, 0, 1)
        shipping = (1, 0, 2)
        destination = (1, 0, 3)
        nested = (1, 0, 4)
        self.assertTrue(symbol_archive._directory_chains_overlap([common, shipping], [common, shipping]))
        self.assertTrue(symbol_archive._directory_chains_overlap([common, shipping, destination], [common, shipping]))
        self.assertFalse(symbol_archive._directory_chains_overlap([common, destination], [common, shipping, nested]))

    def create(self, destination=None, **changes):
        args = dict(image_path=self.image, pdb_path=self.pdb,
                    destination=destination or self.archive_dir / "archive.zip",
                    ship_root=self.ship, build_id="build-123",
                    source_commit="a" * 40, toolchain="MSVC 14.44 / SDK 10.0.26100.0")
        args.update(changes)
        return symbol_archive.create_archive(**args)

    @unittest.skipUnless(os.name == "nt", "MSVC symbol archive publication is Windows-only")
    def test_archive_binds_exact_image_and_pdb_identity(self):
        manifest = self.create()
        self.assertEqual(manifest["image"]["sha256"], __import__("hashlib").sha256(self.image.read_bytes()).hexdigest())
        self.assertEqual(manifest["pdb"]["codeview_guid"], "47" * 16)
        with zipfile.ZipFile(self.archive_dir / "archive.zip") as archive:
            self.assertEqual(set(archive.namelist()), {"manifest.json", "symbols/build-123.pdb"})
            self.assertEqual(json.loads(archive.read("manifest.json")), manifest)
            self.assertEqual(archive.read("symbols/build-123.pdb"), self.pdb.read_bytes())

    def test_mismatched_guid_or_age_is_refused_without_archive(self):
        self.pdb.write_bytes(build_pdb(guid=b"X" * 16))
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "does not match"):
            self.create()
        self.assertFalse((self.archive_dir / "archive.zip").exists())
        self.pdb.write_bytes(build_pdb(age=2))
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "does not match"):
            self.create()

    def test_missing_pdb_is_refused(self):
        self.pdb.unlink()
        with self.assertRaises(FileNotFoundError):
            self.create()

    @unittest.skipUnless(os.name == "nt", "MSVC symbol archive publication is Windows-only")
    def test_preexisting_destination_is_never_overwritten(self):
        destination = self.archive_dir / "archive.zip"
        destination.write_bytes(b"keep")
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "already exists"):
            self.create(destination)
        self.assertEqual(destination.read_bytes(), b"keep")

    def test_image_and_destination_must_be_separate_from_shipping_tree(self):
        elsewhere = self.symbols / "not-shipped.exe"
        elsewhere.write_bytes(build_pe())
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "inside the declared"):
            self.create(image_path=elsewhere)
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "separate from shipping"):
            self.create(destination=self.ship / "symbols.zip")

    def test_pdb_must_be_outside_shipping_tree(self):
        in_ship = self.ship / "app.pdb"
        in_ship.write_bytes(build_pdb())
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "outside the shipping"):
            self.create(pdb_path=in_ship)

    @unittest.skipUnless(os.name == "nt", "MSVC symbol archive publication is Windows-only")
    def test_invalid_archive_write_leaves_no_partial_destination(self):
        original = symbol_archive._rename_staged_windows_file

        def collide_then_publish(file_handle, temporary, destination, set_info):
            destination.write_bytes(b"keep")
            original(file_handle, temporary, destination, set_info)

        with mock.patch.object(symbol_archive, "_rename_staged_windows_file", side_effect=collide_then_publish):
            with self.assertRaisesRegex(OSError, "atomically publish"):
                self.create()
        self.assertEqual((self.archive_dir / "archive.zip").read_bytes(), b"keep")
        self.assertEqual(list(self.archive_dir.glob(".archive.zip.*.tmp")), [])

    @unittest.skipUnless(os.name == "nt", "MSVC symbol archive publication is Windows-only")
    def test_locked_ancestors_and_staging_file_resist_namespace_swaps(self):
        original = symbol_archive._rename_staged_windows_file
        moved_parent = self.root / "archive-output-moved"
        moved_temp = self.root / "staging-moved.tmp"

        def attack_then_publish(file_handle, temporary, destination, set_info):
            with self.assertRaises(OSError):
                self.archive_dir.rename(moved_parent)
            with self.assertRaises(OSError):
                temporary.rename(moved_temp)
            original(file_handle, temporary, destination, set_info)

        with mock.patch.object(symbol_archive, "_rename_staged_windows_file", side_effect=attack_then_publish):
            self.create()
        self.assertTrue((self.archive_dir / "archive.zip").is_file())
        self.assertFalse((self.ship / "archive.zip").exists())
        self.assertFalse(moved_parent.exists())
        self.assertFalse(moved_temp.exists())

    def test_corrupt_msf_is_refused(self):
        self.pdb.write_bytes(b"not a pdb")
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "not MSF"):
            self.create()

    def test_codeview_header_without_path_is_refused(self):
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "NUL-terminated"):
            symbol_archive._pe_codeview(build_pe(record_size=24, pdb_path=b""))

    def test_codeview_truncated_unterminated_path_is_refused(self):
        with self.assertRaisesRegex(symbol_archive.ArchiveError, "NUL-terminated"):
            symbol_archive._pe_codeview(build_pe(record_size=28, pdb_path=b"app."))


if __name__ == "__main__":
    unittest.main()
