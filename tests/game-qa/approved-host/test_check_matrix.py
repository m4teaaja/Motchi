import contextlib
import copy
import hashlib
import io
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

import check_matrix


CANDIDATE = "a" * 64
ZERO = "0" * 64


def combination(cid, mode, gpu, claimed=False, launcher="fixture-launcher"):
    return {
        "id": cid, "os": "Windows 11 x64", "minecraft": "26.3", "java": "25",
        "launcher": launcher, "gpu": gpu, "window_mode": mode, "monitors": "single",
        "dpi_scaling": "100%", "channel": "Dev", "status": "BLOCKED",
        "claimed": claimed, "optional": False, "reason": "fixture",
    }


def minimal_matrix():
    return {
        "schema_version": 1,
        "title": "fixture matrix",
        "dimensions": {
            "os": ["Windows 11 x64"], "minecraft": ["26.3"], "java": ["25"],
            "launcher": ["fixture-launcher"], "gpu": ["NVIDIA", "AMD"],
            "window_mode": ["windowed", "borderless"], "monitors": ["single"],
            "dpi_scaling": ["100%"], "channel": ["Dev"],
        },
        "scenarios": [
            {"id": "s-one", "title": "one", "source": "fixture", "required": True},
            {"id": "s-two", "title": "two", "source": "fixture", "required": True,
             "window_modes": ["borderless"]},
            {"id": "s-opt", "title": "optional", "source": "fixture", "required": False},
        ],
        "combinations": [
            combination("c-win", "windowed", "NVIDIA"),
            combination("c-bl", "borderless", "AMD"),
        ],
    }


class CheckMatrixTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.matrix_path = self.root / "matrix.json"
        self.results_dir = self.root / "results"
        self.results_dir.mkdir()
        self.results_path = self.results_dir / "results.json"
        self.write_json(self.matrix_path, minimal_matrix())

    def tearDown(self):
        self._tmp.cleanup()

    # helpers
    def write_json(self, path, doc):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(doc), encoding="utf-8")

    def set_matrix(self, doc):
        self.write_json(self.matrix_path, doc)

    def evidence(self, name, content=b"evidence"):
        path = self.results_dir / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
        return {"path": name, "sha256": hashlib.sha256(content).hexdigest()}

    def result(self, cid, sid, status="PASS", **over):
        entry = {"combination": cid, "scenario": sid, "status": status,
                 "artifact_sha256": CANDIDATE, "author": "alice", "reviewer": "bob",
                 "evidence": None}
        if status == "PASS":
            entry["evidence"] = self.evidence("ev/" + cid + "-" + sid + ".txt",
                                              (cid + " " + sid).encode("utf-8"))
        entry.update(over)
        return entry

    def write_results(self, entries, candidate=CANDIDATE):
        doc = {"schema_version": 1,
               "candidate": {"artifact_sha256": candidate, "label": "fixture candidate"},
               "results": entries}
        self.write_json(self.results_path, doc)

    def check(self, with_results=True):
        return check_matrix.run(self.matrix_path, self.results_path if with_results else None)

    def assert_unbacked(self, entries, fragment):
        self.write_results(entries)
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(len(summary["unbacked_passes"]), 1)
        self.assertIn(fragment, summary["unbacked_passes"][0]["reason"])
        return summary

    def assert_invalid(self):
        code, summary = self.check()
        self.assertEqual(code, 2)
        self.assertFalse(summary["valid"])

    # committed matrix
    def test_committed_matrix_is_valid_and_nothing_is_claimable(self):
        code, summary = check_matrix.run(check_matrix.DEFAULT_MATRIX, None)
        self.assertEqual(code, 0)
        self.assertTrue(summary["valid"])
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(summary["claimed"], [])
        self.assertEqual(summary["accepted_passes"], 0)
        self.assertEqual(len(summary["combinations"]), 21)
        for item in summary["combinations"]:
            self.assertIn(item["declared_status"], {"BLOCKED", "NOT_RUN"})
            self.assertFalse(item["claimable"])
            self.assertIn("launcher", item["placeholder_dimensions"])

    def test_committed_matrix_covers_owner_requirements(self):
        raw = json.loads(check_matrix.DEFAULT_MATRIX.read_text(encoding="utf-8"))
        scenario_ids = {item["id"] for item in raw["scenarios"]}
        for required in (
            "startup-recovery-actions", "startup-normal-resume", "overlay-clickgui-open-closed",
            "overlay-repeated-open-close", "screen-transitions", "resize",
            "fullscreen-transitions", "minimize-restore", "device-loss-in-game",
            "nested-frames-world-load-save-disconnect", "shutdown-cleanup",
            "unsupported-profile-rejection",
        ):
            self.assertIn(required, scenario_ids)
        dims = raw["dimensions"]
        self.assertEqual(dims["os"], ["Windows 10 x64", "Windows 11 x64"])
        self.assertEqual(dims["minecraft"], ["26.3"])
        self.assertEqual(dims["java"], ["25"])
        self.assertEqual(set(dims["gpu"]), {"NVIDIA", "AMD", "Intel"})
        self.assertEqual(set(dims["window_mode"]), {"windowed", "borderless", "exclusive"})

    def test_exclusive_combinations_are_marked_optional(self):
        raw = json.loads(check_matrix.DEFAULT_MATRIX.read_text(encoding="utf-8"))
        for item in raw["combinations"]:
            self.assertEqual(item["optional"], item["window_mode"] == "exclusive")

    # claims
    def test_no_results_means_claimed_combination_is_unbacked(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        code, summary = self.check(with_results=False)
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(summary["unbacked_claims"], ["c-win"])

    def test_unclaimed_combination_without_results_exits_zero(self):
        code, summary = self.check(with_results=False)
        self.assertEqual(code, 0)
        self.assertEqual(summary["claimable"], [])
        self.assertIsNone(summary["candidate"])

    def test_all_required_passes_make_claims_backed(self):
        doc = minimal_matrix()
        for item in doc["combinations"]:
            item["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one"),
                            self.result("c-bl", "s-one"),
                            self.result("c-bl", "s-two")])
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["claimable"], ["c-bl", "c-win"])
        self.assertEqual(summary["unbacked_claims"], [])
        self.assertEqual(summary["accepted_passes"], 3)

    def test_scenarios_are_scoped_by_window_mode(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["claimable"], ["c-win"])

    def test_optional_scenario_does_not_block_a_claim(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 0)
        combo = {item["id"]: item for item in summary["combinations"]}["c-win"]
        self.assertEqual(combo["missing"], [])

    def test_missing_required_scenario_blocks_claim(self):
        doc = minimal_matrix()
        doc["combinations"][1]["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-bl", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(summary["unbacked_claims"], ["c-bl"])
        combo = {item["id"]: item for item in summary["combinations"]}["c-bl"]
        self.assertEqual(combo["missing"], ["s-two"])

    def test_fail_status_is_never_a_pass(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one", status="FAIL", evidence=None)])
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["accepted_passes"], 0)
        self.assertEqual(summary["claimable"], [])

    def test_non_pass_statuses_need_no_evidence(self):
        self.write_results([
            self.result("c-win", "s-one", status="BLOCKED", artifact_sha256=None,
                        author=None, reviewer=None),
            self.result("c-bl", "s-one", status="NOT_RUN", artifact_sha256=None,
                        author=None, reviewer=None),
        ])
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["unbacked_passes"], [])
        self.assertEqual(summary["claimable"], [])

    def test_placeholder_dimension_is_never_claimable(self):
        doc = minimal_matrix()
        doc["combinations"][0]["launcher"] = "UNRECORDED"
        doc["dimensions"]["launcher"].append("UNRECORDED")
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        combo = {item["id"]: item for item in summary["combinations"]}["c-win"]
        self.assertEqual(combo["placeholder_dimensions"], ["launcher"])

    # PASS evidence rules
    def test_pass_with_different_digest_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", artifact_sha256="b" * 64)], "digest")

    def test_pass_without_digest_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", artifact_sha256=None)], "digest")

    def test_pass_without_reviewer_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", reviewer=None)], "reviewer")

    def test_reviewer_equal_to_author_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", author="alice", reviewer=" ALICE ")],
                             "reviewer is the author")

    def test_pass_without_evidence_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", evidence=None)], "evidence")

    def test_evidence_content_change_is_unbacked(self):
        entry = self.result("c-win", "s-one")
        (self.results_dir / entry["evidence"]["path"]).write_bytes(b"tampered")
        self.assert_unbacked([entry], "sha256 does not match")

    def test_missing_evidence_file_is_unbacked(self):
        entry = self.result("c-win", "s-one")
        (self.results_dir / entry["evidence"]["path"]).unlink()
        self.assert_unbacked([entry], "missing")

    def test_evidence_directory_is_not_a_file(self):
        (self.results_dir / "dirref").mkdir()
        entry = self.result("c-win", "s-one", evidence={"path": "dirref", "sha256": ZERO})
        self.assert_unbacked([entry], "missing")

    def test_evidence_through_symlink_is_unbacked(self):
        real = self.results_dir / "real"
        real.mkdir()
        content = b"linked"
        (real / "x.txt").write_bytes(content)
        link = self.results_dir / "linkdir"
        try:
            os.symlink(real, link, target_is_directory=True)
        except OSError:
            if os.name != "nt":
                self.skipTest("symlink creation not permitted on this host (NOT_RUN)")
            completed = subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(real)],
                                       capture_output=True, check=False)
            if completed.returncode != 0:
                self.skipTest("symlink and junction creation not permitted on this host (NOT_RUN)")
        entry = self.result("c-win", "s-one", evidence={
            "path": "linkdir/x.txt", "sha256": hashlib.sha256(content).hexdigest()})
        self.assert_unbacked([entry], "symlink")

    def test_evidence_path_rules_are_structural(self):
        for bad in ("../matrix.json", "/etc/passwd", "C:/x.txt", "ev\\x.txt",
                    "ev//x.txt", "./x.txt", "ev/../x.txt", "", "ev/", "a\nb.txt"):
            with self.subTest(path=bad):
                entry = self.result("c-win", "s-one", evidence={"path": bad, "sha256": ZERO})
                self.write_results([entry])
                code, _ = self.check()
                self.assertEqual(code, 2)

    # structural rejection (exit 2)
    def test_candidate_digest_must_be_lowercase_hex64(self):
        self.write_results([], candidate="ABC")
        self.assert_invalid()

    def test_pass_digest_must_be_lowercase_hex64(self):
        self.write_results([self.result("c-win", "s-one", artifact_sha256="A" * 64)])
        self.assert_invalid()

    def test_duplicate_cell_is_invalid(self):
        self.write_results([self.result("c-win", "s-one"), self.result("c-win", "s-one")])
        self.assert_invalid()

    def test_unknown_field_in_result_is_invalid(self):
        entry = self.result("c-win", "s-one")
        entry["extra"] = True
        self.write_results([entry])
        self.assert_invalid()

    def test_unknown_scenario_and_combination_are_invalid(self):
        self.write_results([self.result("c-win", "no-such-scenario", status="FAIL", evidence=None)])
        self.assert_invalid()
        self.write_results([self.result("c-nope", "s-one", status="FAIL", evidence=None)])
        self.assert_invalid()

    def test_unknown_status_is_invalid(self):
        self.write_results([self.result("c-win", "s-one", status="PASSED", evidence=None)])
        self.assert_invalid()

    def test_missing_candidate_is_invalid(self):
        doc = {"schema_version": 1, "results": []}
        self.write_json(self.results_path, doc)
        self.assert_invalid()

    def test_unsupported_schema_versions_are_invalid(self):
        for value in (2, 0, True, "1"):
            with self.subTest(value=value):
                doc = minimal_matrix()
                doc["schema_version"] = value
                self.set_matrix(doc)
                code, _ = self.check(with_results=False)
                self.assertEqual(code, 2)
        self.set_matrix(minimal_matrix())
        self.write_json(self.results_path, {"schema_version": 2, "candidate": {
            "artifact_sha256": CANDIDATE, "label": "x"}, "results": []})
        self.assert_invalid()

    def test_duplicate_keys_are_invalid_in_both_files(self):
        text = json.dumps(minimal_matrix())
        self.matrix_path.write_text(
            text.replace('"schema_version": 1', '"schema_version": 1, "schema_version": 1', 1),
            encoding="utf-8")
        code, _ = self.check(with_results=False)
        self.assertEqual(code, 2)
        self.set_matrix(minimal_matrix())
        text = json.dumps({"schema_version": 1, "candidate": {
            "artifact_sha256": CANDIDATE, "label": "x"}, "results": []})
        self.results_path.write_text(
            text.replace('"schema_version": 1', '"schema_version": 1, "schema_version": 1', 1),
            encoding="utf-8")
        self.assert_invalid()

    def test_malformed_json_and_missing_results_file_are_invalid(self):
        self.matrix_path.write_text("{", encoding="utf-8")
        code, _ = self.check(with_results=False)
        self.assertEqual(code, 2)
        self.set_matrix(minimal_matrix())
        code, _ = self.check(with_results=True)
        self.assertEqual(code, 2)

    def test_non_standard_json_constants_are_invalid(self):
        text = json.dumps(minimal_matrix()).replace('"title": "fixture matrix"',
                                                     '"title": "fixture matrix", "x": NaN', 1)
        self.matrix_path.write_text(text, encoding="utf-8")
        code, _ = self.check(with_results=False)
        self.assertEqual(code, 2)

    def test_matrix_rejects_unknown_fields_and_values(self):
        cases = {
            "top": lambda d: d.update({"extra": 1}),
            "dimension value": lambda d: d["combinations"][0].update({"gpu": "VIA"}),
            "declared status": lambda d: d["combinations"][0].update({"status": "PASS"}),
            "window mode": lambda d: d["scenarios"][1].update({"window_modes": ["fullscreen"]}),
            "duplicate scenario": lambda d: d["scenarios"].append(copy.deepcopy(d["scenarios"][0])),
            "no required scenario": lambda d: [s.update({"required": False}) for s in d["scenarios"]],
            "unknown dimension": lambda d: d["dimensions"].update({"extra": ["x"]}),
        }
        for name, mutate in cases.items():
            with self.subTest(case=name):
                doc = minimal_matrix()
                mutate(doc)
                self.set_matrix(doc)
                code, _ = self.check(with_results=False)
                self.assertEqual(code, 2)

    def test_results_reject_unknown_field_at_top_level(self):
        self.write_json(self.results_path, {"schema_version": 1, "candidate": {
            "artifact_sha256": CANDIDATE, "label": "x"}, "results": [], "extra": 1})
        self.assert_invalid()

    # output and CLI
    def test_summary_is_deterministic_and_path_free(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one"), self.result("c-bl", "s-one", status="FAIL", evidence=None)])
        _, first = self.check()
        _, second = self.check()
        text = json.dumps(first, sort_keys=True, indent=2)
        self.assertEqual(text, json.dumps(second, sort_keys=True, indent=2))
        self.assertNotIn(str(self.root), text)

    def test_cli_exit_codes(self):
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            code = check_matrix.main(["--matrix", str(self.matrix_path)])
        self.assertEqual(code, 0)
        self.assertTrue(json.loads(buffer.getvalue())["valid"])

        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(check_matrix.main(["--matrix", str(self.matrix_path)]), 1)

        self.matrix_path.write_text("[]", encoding="utf-8")
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            code = check_matrix.main(["--matrix", str(self.matrix_path)])
        self.assertEqual(code, 2)
        self.assertFalse(json.loads(buffer.getvalue())["valid"])


if __name__ == "__main__":
    unittest.main()
