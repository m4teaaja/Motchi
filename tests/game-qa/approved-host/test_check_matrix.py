import contextlib
import copy
import hashlib
import io
import json
import os
import subprocess
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

import check_matrix


CANDIDATE = "a" * 64
ZERO = "0" * 64
FEATURE_AUTHOR = "carol"


def combination(cid, mode, gpu, claimed=False, launcher="fixture-launcher", status="BLOCKED"):
    return {
        "id": cid, "os": "Windows 11 x64", "minecraft": "26.3", "java": "25",
        "launcher": launcher, "gpu": gpu, "window_mode": mode, "monitors": "single",
        "dpi_scaling": "100%", "channel": "Dev", "status": status,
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
            {"id": "world-aligned-projection", "title": "world", "source": "fixture",
             "required": False},
        ],
        "combinations": [
            combination("c-win", "windowed", "NVIDIA"),
            combination("c-bl", "borderless", "AMD"),
        ],
    }


class FixtureCase(unittest.TestCase):
    """Fixture matrices are unpinned; only the test suite may use pinned=False."""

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

    def write_json(self, path, doc):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(doc), encoding="utf-8")

    def write_bytes(self, relative, data):
        path = self.results_dir / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return hashlib.sha256(data).hexdigest()

    def set_matrix(self, doc):
        self.write_json(self.matrix_path, doc)

    def profile_for(self, cid):
        """The exact profile of a combination row in the fixture matrix on disk."""
        doc = json.loads(self.matrix_path.read_text(encoding="utf-8"))
        row = {item["id"]: item for item in doc["combinations"]}[cid]
        return {dim: row[dim] for dim in check_matrix.DIMENSIONS}

    def evidence_bytes(self, cid, sid, **over):
        record = {"schema_version": 1, "artifact_sha256": CANDIDATE, "combination": cid,
                  "scenario": sid, "profile": self.profile_for(cid), "outcome": "PASS",
                  "author": "alice", "assertions": [{"name": "checks", "result": "PASS"}]}
        record.update(over)
        return json.dumps(record).encode("utf-8")

    def result(self, cid, sid, status="PASS", evidence_over=None, approval_over=None, **over):
        """Build a results entry; PASS gets a valid evidence and approval record on disk."""
        entry = {"combination": cid, "scenario": sid, "status": status,
                 "artifact_sha256": CANDIDATE, "author": "alice",
                 "evidence": None, "approval": None}
        if status == "PASS":
            name = "ev/" + cid + "-" + sid + ".json"
            ev_sha = self.write_bytes(name, self.evidence_bytes(cid, sid, **(evidence_over or {})))
            entry["evidence"] = {"path": name, "sha256": ev_sha}
            approval = {"schema_version": 1, "artifact_sha256": CANDIDATE,
                        "evidence_sha256": ev_sha, "verdict": "APPROVED", "reviewer": "bob"}
            approval.update(approval_over or {})
            ap_name = "approvals/" + cid + "-" + sid + ".json"
            ap_sha = self.write_bytes(ap_name, json.dumps(approval).encode("utf-8"))
            entry["approval"] = {"path": ap_name, "sha256": ap_sha}
        entry.update(over)
        return entry

    def write_results(self, entries, candidate=CANDIDATE, feature_author=FEATURE_AUTHOR,
                      world_aligned=False):
        doc = {"schema_version": 1,
               "candidate": {"artifact_sha256": candidate, "label": "fixture candidate",
                             "feature_author": feature_author,
                             "world_aligned_content": world_aligned},
               "results": entries}
        self.write_json(self.results_path, doc)

    def check(self, with_results=True):
        return check_matrix.run(self.matrix_path,
                                self.results_path if with_results else None, pinned=False)

    def assert_invalid(self):
        code, summary = self.check()
        self.assertEqual(code, 2)
        self.assertFalse(summary["valid"])

    def assert_unbacked(self, entries, fragment):
        self.write_results(entries)
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(len(summary["unbacked_passes"]), 1)
        self.assertIn(fragment, summary["unbacked_passes"][0]["reason"])
        return summary


class CommittedMatrixTests(unittest.TestCase):
    def run_committed(self, results_path=None):
        return check_matrix.run(check_matrix.DEFAULT_MATRIX, results_path, pinned=True)

    def test_committed_matrix_is_pinned_and_nothing_is_claimable(self):
        code, summary = self.run_committed()
        self.assertEqual(code, 0)
        self.assertTrue(summary["matrix_pinned"])
        self.assertEqual(summary["matrix_sha256"], check_matrix.PINNED_MATRIX_SHA256)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(summary["claimed"], [])
        self.assertEqual(len(summary["combinations"]), 42)
        for item in summary["combinations"]:
            self.assertEqual(item["declared_status"], "BLOCKED")
            self.assertIn("launcher", item["placeholder_dimensions"])

    def test_identity_limitation_is_stated(self):
        _, summary = self.run_committed()
        self.assertIn("cannot prove", summary["identity_limitation"])
        self.assertIn("never replaces human review", summary["identity_limitation"])

    def test_tampered_copy_of_committed_matrix_is_rejected_when_pinned(self):
        doc = json.loads(check_matrix.DEFAULT_MATRIX.read_text(encoding="utf-8"))
        doc["combinations"][0]["claimed"] = True
        doc["combinations"][0]["status"] = "NOT_RUN"
        tampered = Path(tempfile.mkdtemp()) / "matrix.json"
        tampered.write_text(json.dumps(doc), encoding="utf-8")
        code, summary = check_matrix.run(tampered, None, pinned=True)
        self.assertEqual(code, 2)
        self.assertIn("pinned", summary["error"])

    def test_pinned_parse_rejects_changed_required_set_and_platform(self):
        raw = json.loads(check_matrix.DEFAULT_MATRIX.read_text(encoding="utf-8"))
        weaker = copy.deepcopy(raw)
        weaker["scenarios"][0]["required"] = False
        with self.assertRaises(check_matrix.InvalidInput):
            check_matrix.parse_matrix(weaker, pinned=True)
        platform = copy.deepcopy(raw)
        platform["dimensions"]["gpu"].append("VIA")
        with self.assertRaises(check_matrix.InvalidInput):
            check_matrix.parse_matrix(platform, pinned=True)
        check_matrix.parse_matrix(weaker, pinned=False)

    def test_committed_placeholder_profile_passes_are_unbacked_and_not_claimable(self):
        # The committed rows use UNRECORDED launcher placeholders, so no PASS can be backed.
        raw = json.loads(check_matrix.DEFAULT_MATRIX.read_text(encoding="utf-8"))
        matrix = check_matrix.parse_matrix(raw, pinned=True)
        fixture = FixtureCase()
        fixture.setUp()
        try:
            fixture.set_matrix(raw)
            entries = []
            for sid, scenario in matrix["scenarios"].items():
                if scenario["required"] and (scenario["window_modes"] is None
                                             or "windowed" in scenario["window_modes"]):
                    entries.append(fixture.result("H01-A-stable", sid))
            fixture.write_results(entries)
            code, summary = self.run_committed(fixture.results_path)
            self.assertEqual(summary["claimable"], [])
            self.assertEqual(code, 1)
            self.assertEqual(len(summary["unbacked_passes"]), len(entries))
            for item in summary["unbacked_passes"]:
                self.assertIn("placeholder", item["reason"])
        finally:
            fixture._tmp.cleanup()

    def test_committed_matrix_covers_owner_requirements(self):
        raw = json.loads(check_matrix.DEFAULT_MATRIX.read_text(encoding="utf-8"))
        ids = {item["id"] for item in raw["scenarios"]}
        for required in (
            # OD-01 full flow
            "od01-single-jvm-argument", "od01-temporary-suspension", "od01-verified-temporary-loader",
            "od01-current-authorization", "od01-fresh-signed-runtime",
            "od01-verified-native-provisioning", "od01-normal-resume-and-cleanup",
            # OD-05 actions
            "startup-recovery-actions", "startup-retry-bounded", "startup-continue-without-motchi",
            "startup-exit-safe-abort", "startup-unattended-bounded",
            # lifecycle / threading
            "no-unload-while-active", "surface-events-non-reentrant",
            # OD-09
            "od09-diagnostic-render-component", "session-long-operation",
            "clickgui-visibility-never-suspends-rendering", "overlay-clickgui-open-closed",
            "overlay-repeated-open-close", "screen-transitions", "resize", "fullscreen-transitions",
            "minimize-restore", "shutdown-cleanup",
            # Q14
            "device-loss-in-game", "nested-frames-world-load-save-disconnect",
            "unsupported-profile-rejection", "faulty-signed-packaging-rejected",
            "main-menu-and-world", "stop-during-load-and-in-world",
            "fullscreen-frame-accurate-capture", "focus-cursor-ime-capture",
            # Q15
            "q15-mixed-dpi-resolution-comparison", "q15-per-process-accounting",
            "q15-instrumentation-separation", "q15-matched-vanilla-baseline", "perf-soak-budgets",
        ):
            with self.subTest(scenario=required):
                self.assertIn(required, ids)

    def test_committed_dimensions_match_owner_platforms(self):
        raw = json.loads(check_matrix.DEFAULT_MATRIX.read_text(encoding="utf-8"))
        dims = raw["dimensions"]
        self.assertEqual(set(dims["os"]), {"Windows 10 x64", "Windows 11 x64"})
        self.assertEqual(dims["minecraft"], ["26.3"])
        self.assertEqual(dims["java"], ["25"])
        self.assertEqual(set(dims["gpu"]), {"NVIDIA", "AMD", "Intel"})
        self.assertEqual(set(dims["window_mode"]), {"windowed", "borderless", "exclusive"})
        self.assertEqual(dims["launcher"], ["UNRECORDED-LANE-A", "UNRECORDED-LANE-B"])

    def test_exclusive_combinations_are_optional(self):
        raw = json.loads(check_matrix.DEFAULT_MATRIX.read_text(encoding="utf-8"))
        for item in raw["combinations"]:
            self.assertEqual(item["optional"], item["window_mode"] == "exclusive")

    def test_matrix_cli_takes_no_matrix_option(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                check_matrix.main(["--matrix", "anything.json"])


class ClaimTests(FixtureCase):
    def test_no_results_means_claimed_combination_is_unbacked(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        doc["combinations"][0]["status"] = "NOT_RUN"
        self.set_matrix(doc)
        code, summary = self.check(with_results=False)
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(summary["unbacked_claims"], ["c-win"])

    def test_unclaimed_combination_without_results_exits_zero(self):
        code, summary = self.check(with_results=False)
        self.assertEqual(code, 0)
        self.assertIsNone(summary["candidate"])

    def test_all_required_passes_make_claims_backed(self):
        doc = minimal_matrix()
        for item in doc["combinations"]:
            item["claimed"] = True
            item["status"] = "NOT_RUN"
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one"),
                            self.result("c-bl", "s-one"),
                            self.result("c-bl", "s-two")])
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["claimable"], ["c-bl", "c-win"])
        self.assertEqual(summary["accepted_passes"], 3)

    def test_declared_blocked_is_never_claimable(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(summary["unbacked_claims"], ["c-win"])

    def test_declared_not_run_with_all_passes_is_claimable(self):
        doc = minimal_matrix()
        doc["combinations"][0]["status"] = "NOT_RUN"
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        _, summary = self.check()
        self.assertEqual(summary["claimable"], ["c-win"])

    def test_scenarios_are_scoped_by_window_mode(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        doc["combinations"][0]["status"] = "NOT_RUN"
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["claimable"], ["c-win"])

    def test_optional_scenario_does_not_block_a_claim(self):
        doc = minimal_matrix()
        doc["combinations"][0]["status"] = "NOT_RUN"
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        _, summary = self.check()
        combo = {item["id"]: item for item in summary["combinations"]}["c-win"]
        self.assertEqual(combo["missing"], [])
        self.assertEqual(summary["claimable"], ["c-win"])

    def test_every_applicable_required_scenario_is_needed(self):
        doc = minimal_matrix()
        doc["combinations"][1]["claimed"] = True
        doc["combinations"][1]["status"] = "NOT_RUN"
        self.set_matrix(doc)
        self.write_results([self.result("c-bl", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        combo = {item["id"]: item for item in summary["combinations"]}["c-bl"]
        self.assertEqual(combo["missing"], ["s-two"])

    def test_fail_status_is_never_a_pass(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        doc["combinations"][0]["status"] = "NOT_RUN"
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one", status="FAIL")])
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["accepted_passes"], 0)

    def test_non_pass_statuses_need_no_evidence(self):
        self.write_results([
            self.result("c-win", "s-one", status="BLOCKED", artifact_sha256=None, author=None),
            self.result("c-bl", "s-one", status="NOT_RUN", artifact_sha256=None, author=None),
        ])
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["unbacked_passes"], [])

    def test_placeholder_lane_is_never_claimable(self):
        doc = minimal_matrix()
        doc["combinations"][0]["launcher"] = "UNRECORDED-LANE-A"
        doc["dimensions"]["launcher"].append("UNRECORDED-LANE-A")
        doc["combinations"][0]["claimed"] = True
        doc["combinations"][0]["status"] = "NOT_RUN"
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(summary["unbacked_claims"], ["c-win"])
        self.assertIn("placeholder", summary["unbacked_passes"][0]["reason"])
        combo = {item["id"]: item for item in summary["combinations"]}["c-win"]
        self.assertEqual(combo["placeholder_dimensions"], ["launcher"])


class EvidenceBindingTests(FixtureCase):
    def test_wrong_artifact_digest_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", artifact_sha256="b" * 64)], "digest")

    def test_missing_digest_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", artifact_sha256=None)], "digest")

    def test_missing_run_author_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", author=None)], "run author")

    def test_pass_without_evidence_reference_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", evidence=None)], "evidence")

    def test_pass_without_approval_reference_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", approval=None)], "approval")

    def test_evidence_must_name_same_combination(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          evidence_over={"combination": "c-bl"})],
                             "different combination")

    def test_evidence_must_name_same_scenario(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          evidence_over={"scenario": "s-opt"})],
                             "different scenario")

    def test_evidence_must_name_same_artifact(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          evidence_over={"artifact_sha256": "b" * 64})],
                             "different artifact")

    def test_evidence_must_name_same_run_author(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          evidence_over={"author": "mallory"})],
                             "author differs")

    def test_evidence_outcome_must_be_pass(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          evidence_over={"outcome": "FAIL"})],
                             "outcome")

    def test_failed_assertion_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", evidence_over={
            "assertions": [{"name": "a", "result": "PASS"}, {"name": "b", "result": "FAIL"}]})],
            "assertion")

    def test_empty_assertions_are_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one", evidence_over={"assertions": []})],
                             "no assertions")

    def test_profile_is_required(self):
        self.assert_unbacked([self.result("c-win", "s-one", evidence_over={"profile": " "})],
                             "profile")

    def test_evidence_with_unknown_or_missing_field_is_unbacked(self):
        extra = json.loads(self.evidence_bytes("c-win", "s-one"))
        extra["notes"] = "x"
        ev_bytes = json.dumps(extra).encode("utf-8")
        entry = self.result("c-win", "s-one")
        sha = self.write_bytes(entry["evidence"]["path"], ev_bytes)
        entry["evidence"]["sha256"] = sha
        approval = json.loads((self.results_dir / entry["approval"]["path"]).read_text("utf-8"))
        approval["evidence_sha256"] = sha
        entry["approval"]["sha256"] = self.write_bytes(entry["approval"]["path"],
                                                       json.dumps(approval).encode("utf-8"))
        self.assert_unbacked([entry], "fields")

    def test_evidence_record_that_is_not_json_is_unbacked(self):
        entry = self.result("c-win", "s-one")
        entry["evidence"]["sha256"] = self.write_bytes(entry["evidence"]["path"], b"not json")
        self._fix_approval_for(entry)
        self.assert_unbacked([entry], "evidence: malformed JSON")

    def test_deeply_nested_evidence_record_is_unbacked_not_a_traceback(self):
        entry = self.result("c-win", "s-one")
        entry["evidence"]["sha256"] = self.write_bytes(entry["evidence"]["path"],
                                                       ("[" * 200000).encode("utf-8"))
        self._fix_approval_for(entry)
        self.assert_unbacked([entry], "evidence")

    def _fix_approval_for(self, entry):
        approval = json.loads((self.results_dir / entry["approval"]["path"]).read_text("utf-8"))
        approval["evidence_sha256"] = entry["evidence"]["sha256"]
        entry["approval"]["sha256"] = self.write_bytes(entry["approval"]["path"],
                                                       json.dumps(approval).encode("utf-8"))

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

    def test_evidence_through_symlink_or_junction_is_unbacked(self):
        real = self.results_dir / "real"
        real.mkdir()
        entry = self.result("c-win", "s-one")
        data = (self.results_dir / entry["evidence"]["path"]).read_bytes()
        (real / "x.json").write_bytes(data)
        link = self.results_dir / "linkdir"
        try:
            os.symlink(real, link, target_is_directory=True)
        except OSError:
            if os.name != "nt":
                self.skipTest("symlink creation not permitted on this host (NOT_RUN)")
            completed = subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(real)],
                                       capture_output=True, check=False)
            if completed.returncode != 0:
                self.skipTest("symlink and junction creation not permitted (NOT_RUN)")
        entry["evidence"] = {"path": "linkdir/x.json",
                             "sha256": hashlib.sha256(data).hexdigest()}
        self.assert_unbacked([entry], "symlink")

    def test_evidence_path_rules_are_structural(self):
        for bad in ("../matrix.json", "/etc/passwd", "C:/x.json", "ev\\x.json",
                    "ev//x.json", "./x.json", "ev/../x.json", "", "ev/", "a\nb.json"):
            with self.subTest(path=bad):
                entry = self.result("c-win", "s-one", evidence={"path": bad, "sha256": ZERO})
                self.write_results([entry])
                code, _ = self.check()
                self.assertEqual(code, 2)


class ApprovalTests(FixtureCase):
    def test_reviewer_must_differ_from_run_author(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          approval_over={"reviewer": " ALICE "})],
                             "run author")

    def test_reviewer_must_differ_from_feature_author(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          approval_over={"reviewer": "Carol"})],
                             "feature author")

    def test_rejected_verdict_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          approval_over={"verdict": "REJECTED"})],
                             "REJECTED")

    def test_unknown_verdict_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          approval_over={"verdict": "maybe"})],
                             "not APPROVED")

    def test_approval_must_name_same_artifact(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          approval_over={"artifact_sha256": "b" * 64})],
                             "different artifact")

    def test_approval_must_name_same_evidence_digest(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          approval_over={"evidence_sha256": "c" * 64})],
                             "different evidence digest")

    def test_approval_with_extra_field_is_unbacked(self):
        entry = self.result("c-win", "s-one")
        approval = json.loads((self.results_dir / entry["approval"]["path"]).read_text("utf-8"))
        approval["note"] = "x"
        entry["approval"]["sha256"] = self.write_bytes(entry["approval"]["path"],
                                                       json.dumps(approval).encode("utf-8"))
        self.assert_unbacked([entry], "fields")

    def test_approval_file_tampered_after_hashing_is_unbacked(self):
        entry = self.result("c-win", "s-one")
        (self.results_dir / entry["approval"]["path"]).write_bytes(b"{}")
        self.assert_unbacked([entry], "sha256 does not match")

    def test_approval_path_traversal_is_structural(self):
        entry = self.result("c-win", "s-one")
        entry["approval"] = {"path": "../approval.json", "sha256": ZERO}
        self.write_results([entry])
        code, _ = self.check()
        self.assertEqual(code, 2)


class StructuralTests(FixtureCase):
    def test_candidate_digest_must_be_lowercase_hex64(self):
        self.write_results([], candidate="ABC")
        self.assert_invalid()

    def test_candidate_feature_author_is_required(self):
        doc = {"schema_version": 1, "candidate": {"artifact_sha256": CANDIDATE, "label": "x"},
               "results": []}
        self.write_json(self.results_path, doc)
        self.assert_invalid()

    def test_pass_digest_must_be_lowercase_hex64(self):
        self.write_results([self.result("c-win", "s-one", artifact_sha256="A" * 64)])
        self.assert_invalid()

    def test_duplicate_cell_is_invalid(self):
        self.write_results([self.result("c-win", "s-one"), self.result("c-win", "s-one")])
        self.assert_invalid()

    def test_unknown_field_in_result_is_invalid(self):
        entry = self.result("c-win", "s-one")
        entry["reviewer"] = "bob"
        self.write_results([entry])
        self.assert_invalid()

    def test_unknown_scenario_and_combination_are_invalid(self):
        self.write_results([self.result("c-win", "no-such", status="FAIL")])
        self.assert_invalid()
        self.write_results([self.result("c-nope", "s-one", status="FAIL")])
        self.assert_invalid()

    def test_unknown_status_is_invalid(self):
        self.write_results([self.result("c-win", "s-one", status="PASSED")])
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
            "artifact_sha256": CANDIDATE, "label": "x", "feature_author": "c"}, "results": []})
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
            "artifact_sha256": CANDIDATE, "label": "x", "feature_author": "c"}, "results": []})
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
        text = json.dumps(minimal_matrix()).replace(
            '"title": "fixture matrix"', '"title": "fixture matrix", "x": NaN', 1)
        self.matrix_path.write_text(text, encoding="utf-8")
        code, _ = self.check(with_results=False)
        self.assertEqual(code, 2)

    def test_deeply_nested_matrix_is_exit_2_not_traceback(self):
        self.matrix_path.write_text("[" * 200000 + "]" * 200000, encoding="utf-8")
        code, summary = self.check(with_results=False)
        self.assertEqual(code, 2)
        self.assertFalse(summary["valid"])

    def test_deeply_nested_results_is_exit_2_not_traceback(self):
        self.matrix_path.write_text(json.dumps(minimal_matrix()), encoding="utf-8")
        self.results_path.write_text('{"schema_version": 1, "candidate": ' + "[" * 200000,
                                     encoding="utf-8")
        code, _ = self.check()
        self.assertEqual(code, 2)

    def test_oversized_integer_is_exit_2_not_value_error(self):
        doc = minimal_matrix()
        text = json.dumps(doc)
        big = "1" * 5000
        text = text.replace('"title": "fixture matrix"', '"title": "fixture matrix", "big": ' + big, 1)
        self.matrix_path.write_text(text, encoding="utf-8")
        code, summary = self.check(with_results=False)
        self.assertEqual(code, 2)
        self.assertIn("digit limit", summary["error"])

    def test_oversized_integer_in_results_is_exit_2(self):
        self.set_matrix(minimal_matrix())
        self.results_path.write_text(
            '{"schema_version": 1, "candidate": {"artifact_sha256": "' + CANDIDATE +
            '", "label": "x", "feature_author": "c"}, "results": [{"x": ' + "9" * 5000 + "}]}",
            encoding="utf-8")
        self.assert_invalid()

    def test_oversized_file_is_exit_2(self):
        doc = minimal_matrix()
        doc["title"] = "fixture matrix" + " " * (check_matrix.MAX_MATRIX_BYTES + 10)
        self.set_matrix(doc)
        code, summary = self.check(with_results=False)
        self.assertEqual(code, 2)
        self.assertIn("too large", summary["error"])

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
            "artifact_sha256": CANDIDATE, "label": "x", "feature_author": "c"},
            "results": [], "extra": 1})
        self.assert_invalid()


class WorldAlignedStatementTests(FixtureCase):
    """Finding 1: the candidate must state world_aligned_content either way."""

    def _claim_windowed(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        doc["combinations"][0]["status"] = "NOT_RUN"
        self.set_matrix(doc)

    def test_missing_world_aligned_statement_is_invalid(self):
        self._claim_windowed()
        self.write_json(self.results_path, {"schema_version": 1, "candidate": {
            "artifact_sha256": CANDIDATE, "label": "x", "feature_author": FEATURE_AUTHOR},
            "results": [self.result("c-win", "s-one")]})
        self.assert_invalid()

    def test_non_boolean_world_aligned_statement_is_invalid(self):
        for value in ("yes", 1, None):
            with self.subTest(value=value):
                self._claim_windowed()
                self.write_json(self.results_path, {"schema_version": 1, "candidate": {
                    "artifact_sha256": CANDIDATE, "label": "x", "feature_author": FEATURE_AUTHOR,
                    "world_aligned_content": value}, "results": [self.result("c-win", "s-one")]})
                self.assert_invalid()

    def test_world_aligned_content_makes_scenario_mandatory(self):
        self._claim_windowed()
        self.write_results([self.result("c-win", "s-one")], world_aligned=True)
        code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["claimable"], [])
        self.assertEqual(summary["unbacked_claims"], ["c-win"])
        combo = {item["id"]: item for item in summary["combinations"]}["c-win"]
        self.assertEqual(combo["missing"], ["world-aligned-projection"])

    def test_world_aligned_content_is_claimable_when_covered(self):
        self._claim_windowed()
        self.write_results([self.result("c-win", "s-one"),
                            self.result("c-win", "world-aligned-projection")], world_aligned=True)
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["claimable"], ["c-win"])

    def test_scenario_stays_excluded_when_no_world_aligned_content(self):
        self._claim_windowed()
        self.write_results([self.result("c-win", "s-one")], world_aligned=False)
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["claimable"], ["c-win"])


class ProfileBindingTests(FixtureCase):
    """Finding 2: a PASS profile must state the exact matrix row."""

    def test_free_text_profile_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          evidence_over={"profile": "fixture-profile"})],
                             "profile")

    def test_profile_of_another_combination_is_unbacked(self):
        self.assert_unbacked([self.result("c-win", "s-one",
                                          evidence_over={"profile": self.profile_for("c-bl")})],
                             "differs from the matrix combination")

    def test_profile_version_must_match_exactly(self):
        profile = self.profile_for("c-win")
        profile["minecraft"] = "26.2"
        self.assert_unbacked([self.result("c-win", "s-one", evidence_over={"profile": profile})],
                             "minecraft differs")

    def test_profile_must_state_every_matrix_dimension(self):
        profile = self.profile_for("c-win")
        del profile["java"]
        self.assert_unbacked([self.result("c-win", "s-one", evidence_over={"profile": profile})],
                             "exactly the matrix dimensions")

    def test_profile_with_extra_field_is_unbacked(self):
        profile = self.profile_for("c-win")
        profile["notes"] = "x"
        self.assert_unbacked([self.result("c-win", "s-one", evidence_over={"profile": profile})],
                             "exactly the matrix dimensions")

    def test_placeholder_launcher_pass_is_unbacked(self):
        for lane in ("UNRECORDED-LANE-A", "UNRECORDED-LANE-B"):
            with self.subTest(lane=lane):
                doc = minimal_matrix()
                doc["combinations"][0]["launcher"] = lane
                doc["dimensions"]["launcher"].append(lane)
                self.set_matrix(doc)
                self.assert_unbacked([self.result("c-win", "s-one")], "placeholder")

    def test_exact_matrix_profile_is_backed(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        doc["combinations"][0]["status"] = "NOT_RUN"
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one")])
        code, summary = self.check()
        self.assertEqual(code, 0)
        self.assertEqual(summary["claimable"], ["c-win"])


class BoundedRecordReadTests(FixtureCase):
    """Finding 3: an oversized record is refused without a whole-file read."""

    def test_oversized_sparse_record_is_refused_without_whole_file_read(self):
        big_dir = self.results_dir / "big"
        big_dir.mkdir()
        big = big_dir / "huge.json"
        with big.open("wb") as handle:
            handle.seek(check_matrix.MAX_RECORD_BYTES * 4)
            handle.write(b"x")
        entry = self.result("c-win", "s-one")
        entry["evidence"] = {"path": "big/huge.json", "sha256": ZERO}
        target = big.resolve()
        original = Path.read_bytes

        def guarded_read(path):
            if path.resolve() == target:
                raise AssertionError("whole-file read of an oversized record")
            return original(path)

        with mock.patch.object(Path, "read_bytes", guarded_read):
            self.write_results([entry])
            code, summary = self.check()
        self.assertEqual(code, 1)
        self.assertEqual(summary["unbacked_passes"][0]["reason"], "evidence: file too large")

    def test_record_exactly_at_the_limit_is_read_and_checked(self):
        sha = self.write_bytes("edge.json", b"x" * check_matrix.MAX_RECORD_BYTES)
        entry = self.result("c-win", "s-one")
        entry["evidence"] = {"path": "edge.json", "sha256": sha}
        self.assert_unbacked([entry], "evidence: malformed JSON")


class BoundedMatrixAndResultsReadTests(FixtureCase):
    """Finding 2: matrix and results reads are bounded even when the size check lies."""

    def test_read_limited_never_reads_past_the_limit(self):
        big = self.root / "big.json"
        with big.open("wb") as handle:
            handle.seek(check_matrix.MAX_RESULTS_BYTES * 2)
            handle.write(b"x")
        stale = types.SimpleNamespace(st_size=1)
        with mock.patch.object(Path, "stat", lambda path: stale):
            with self.assertRaises(check_matrix.InvalidInput) as raised:
                check_matrix.read_limited(big, "results", check_matrix.MAX_RESULTS_BYTES)
        self.assertIn("too large", str(raised.exception))

    def test_read_limited_returns_a_file_exactly_at_the_limit(self):
        path = self.root / "edge.json"
        path.write_bytes(b"x" * 64)
        self.assertEqual(check_matrix.read_limited(path, "results", 64), b"x" * 64)


class OutputTests(FixtureCase):
    def test_summary_is_deterministic_and_path_free(self):
        doc = minimal_matrix()
        doc["combinations"][0]["claimed"] = True
        self.set_matrix(doc)
        self.write_results([self.result("c-win", "s-one"),
                            self.result("c-bl", "s-one", status="FAIL")])
        _, first = self.check()
        _, second = self.check()
        text = json.dumps(first, sort_keys=True, indent=2)
        self.assertEqual(text, json.dumps(second, sort_keys=True, indent=2))
        self.assertNotIn(str(self.root), text)

    def test_cli_results_flag_uses_committed_matrix(self):
        code = None
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            code = check_matrix.main([])
        self.assertEqual(code, 0)
        summary = json.loads(buffer.getvalue())
        self.assertTrue(summary["matrix_pinned"])
        self.assertEqual(summary["claimable"], [])


if __name__ == "__main__":
    unittest.main()
