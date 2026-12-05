#!/usr/bin/env python3
"""Check the approved-host game QA compatibility matrix against recorded evidence.

The checker reads the committed matrix, which is pinned by SHA-256 below, and
the required scenario and platform sets are fixed in this file. The CLI has no
option to load another matrix. A results file records one entry per
(combination, scenario). A PASS entry needs:

- the candidate artifact SHA-256 on the entry, matching the candidate;
- an evidence record (JSON) naming the same artifact, combination, scenario,
  run author, and an outcome PASS with all assertions PASS, checked by
  SHA-256 against the entry. Its profile is an object stating exactly the
  matrix dimensions (OS, Minecraft, Java, launcher, GPU, window mode, monitors,
  DPI scaling, channel), each equal to the value of the named matrix combination;
- an approval record (JSON) naming the same artifact and the evidence SHA-256
  with verdict APPROVED and a reviewer that differs from both the run author
  and the feature author, checked by SHA-256 against the entry.

The candidate states `world_aligned_content` (true or false, mandatory). When
true, the optional scenario `world-aligned-projection` becomes required for
every applicable combination; when false, it is excluded.

A combination is claimable only when its declared status is not BLOCKED, no
platform value is a placeholder, and every applicable required scenario is an
accepted PASS.

Limitation: the checker verifies digests, field bindings and name inequality
only. It cannot prove the identity of a person or their independence. It never
replaces human review.

Standard library only. This checker never runs a game.

Exit codes: 0 valid and nothing unbacked; 1 a PASS or a support claim is not
backed by evidence; 2 invalid input.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

SCHEMA_VERSION = 1
EXIT_OK = 0
EXIT_UNBACKED = 1
EXIT_INVALID = 2

DEFAULT_MATRIX = Path(__file__).resolve().parent / "matrix.json"
PINNED_MATRIX_SHA256 = "e3a1f0593706e3455f197e22e3024800b7298792e87f37f1c21d6fcbd6f3ee3c"

PINNED_DIMENSIONS = {
    "os": frozenset({"Windows 10 x64", "Windows 11 x64"}),
    "minecraft": frozenset({"26.3"}),
    "java": frozenset({"25"}),
    "launcher": frozenset({"UNRECORDED-LANE-A", "UNRECORDED-LANE-B"}),
    "gpu": frozenset({"NVIDIA", "AMD", "Intel"}),
    "window_mode": frozenset({"windowed", "borderless", "exclusive"}),
    "monitors": frozenset({"single", "multiple"}),
    "dpi_scaling": frozenset({"100%", "125%", "150%", "200%"}),
    "channel": frozenset({"Stable", "Beta", "Dev"}),
}
DIMENSIONS = tuple(sorted(PINNED_DIMENSIONS))
PLACEHOLDER_PREFIX = "UNRECORDED"

PINNED_REQUIRED_SCENARIOS = frozenset({
    "od01-single-jvm-argument", "od01-temporary-suspension", "od01-verified-temporary-loader",
    "od01-current-authorization", "od01-fresh-signed-runtime", "od01-verified-native-provisioning",
    "od01-normal-resume-and-cleanup", "startup-recovery-actions", "startup-retry-bounded",
    "startup-continue-without-motchi", "startup-exit-safe-abort", "startup-init-fault",
    "startup-interrupt-exit", "startup-unattended-bounded", "unsupported-profile-rejection",
    "faulty-signed-packaging-rejected", "main-menu-and-world", "stop-during-load-and-in-world",
    "no-unload-while-active", "surface-events-non-reentrant", "focus-cursor-ime-capture",
    "benign-activity-idle-return", "od09-diagnostic-render-component",
    "overlay-clickgui-open-closed", "overlay-repeated-open-close",
    "clickgui-visibility-never-suspends-rendering", "session-long-operation", "screen-transitions",
    "resize", "fullscreen-transitions", "minimize-restore", "device-loss-in-game",
    "nested-frames-world-load-save-disconnect", "shutdown-cleanup",
    "fullscreen-frame-accurate-capture", "perf-soak-budgets",
    "q15-mixed-dpi-resolution-comparison", "q15-per-process-accounting",
    "q15-instrumentation-separation", "q15-matched-vanilla-baseline",
    "primary-install-unchanged",
})
PINNED_OPTIONAL_SCENARIOS = frozenset({"world-aligned-projection"})
# Optional scenarios that become required when the candidate states the flag.
CONDITIONAL_SCENARIOS = {"world-aligned-projection": "world_aligned_content"}

DECLARED_STATUSES = frozenset({"BLOCKED", "NOT_RUN"})
RESULT_STATUSES = frozenset({"PASS", "FAIL", "BLOCKED", "NOT_RUN"})

MAX_MATRIX_BYTES = 512 * 1024
MAX_RESULTS_BYTES = 4 * 1024 * 1024
MAX_RECORD_BYTES = 256 * 1024
MAX_INTEGER_DIGITS = 32

MATRIX_KEYS = frozenset({"schema_version", "title", "dimensions", "scenarios", "combinations"})
SCENARIO_KEYS = frozenset({"id", "title", "source", "required", "window_modes"})
COMBINATION_KEYS = frozenset(DIMENSIONS) | frozenset({"id", "status", "claimed", "optional", "reason"})
RESULTS_KEYS = frozenset({"schema_version", "candidate", "results"})
CANDIDATE_KEYS = frozenset({"artifact_sha256", "label", "feature_author", "world_aligned_content"})
RESULT_KEYS = frozenset({"combination", "scenario", "status", "artifact_sha256", "author", "evidence", "approval"})
REFERENCE_KEYS = frozenset({"path", "sha256"})
EVIDENCE_KEYS = frozenset({"schema_version", "artifact_sha256", "combination", "scenario",
                           "profile", "outcome", "author", "assertions"})
ASSERTION_KEYS = frozenset({"name", "result"})
APPROVAL_KEYS = frozenset({"schema_version", "artifact_sha256", "evidence_sha256", "verdict", "reviewer"})

ID_PATTERN = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,63}")
HEX64 = re.compile(r"[0-9a-f]{64}")

IDENTITY_LIMITATION = (
    "The checker verifies digests, field bindings and name inequality only. It cannot prove "
    "the identity of a person or their independence, and it never replaces human review."
)


class InvalidInput(Exception):
    """A structural problem in an input file. The checker exits with code 2."""


# ---------------------------------------------------------------- strict JSON

def _no_duplicate_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise InvalidInput("duplicate key in JSON object")
        result[key] = value
    return result


def _reject_constant(name):
    raise InvalidInput("non-standard JSON constant")


def _bounded_int(text):
    if len(text.lstrip("-")) > MAX_INTEGER_DIGITS:
        raise InvalidInput("integer literal exceeds the digit limit")
    return int(text)


def parse_json_bytes(data: bytes, label: str):
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        raise InvalidInput(label + " is not valid UTF-8") from None
    try:
        return json.loads(text, object_pairs_hook=_no_duplicate_keys,
                          parse_constant=_reject_constant, parse_int=_bounded_int)
    except json.JSONDecodeError as exc:
        raise InvalidInput("malformed JSON in " + label + " at line " + str(exc.lineno)) from None
    except RecursionError:
        raise InvalidInput(label + " nesting is too deep") from None
    except ValueError:
        raise InvalidInput("invalid number in " + label) from None


def read_limited(path: Path, label: str, limit: int) -> bytes:
    try:
        # Read at most one byte past the limit; the size is never trusted to bound the read.
        with path.open("rb") as handle:
            data = handle.read(limit + 1)
    except OSError:
        raise InvalidInput("cannot read " + label + " file") from None
    if len(data) > limit:
        raise InvalidInput(label + " file is too large")
    return data


# ------------------------------------------------------------ field validators

def _object(value, allowed, required, where):
    if not isinstance(value, dict):
        raise InvalidInput(where + " must be an object")
    extra = sorted(set(value) - set(allowed))
    if extra:
        raise InvalidInput(where + ": unknown field(s): " + ", ".join(extra))
    absent = sorted(set(required) - set(value))
    if absent:
        raise InvalidInput(where + ": missing field(s): " + ", ".join(absent))
    return value


def _schema_version(doc, where):
    value = doc["schema_version"]
    if type(value) is not int or value != SCHEMA_VERSION:
        raise InvalidInput(where + ": unsupported schema_version")


def _text(value, where, allow_null=False):
    if value is None and allow_null:
        return None
    if (not isinstance(value, str) or not value.strip() or len(value) > 200
            or any(ord(ch) < 32 for ch in value)):
        raise InvalidInput(where + ": must be a non-empty single-line string")
    return value


def _flag(value, where):
    if type(value) is not bool:
        raise InvalidInput(where + ": must be true or false")
    return value


def _identifier(value, where):
    if not isinstance(value, str) or not ID_PATTERN.fullmatch(value):
        raise InvalidInput(where + ": invalid identifier")
    return value


def _digest(value, where, allow_null=False):
    if value is None and allow_null:
        return None
    if not isinstance(value, str) or not HEX64.fullmatch(value):
        raise InvalidInput(where + ": must be 64 lowercase hex characters")
    return value


def _relative_path(value, where):
    if not isinstance(value, str) or not value or len(value) > 240:
        raise InvalidInput(where + ": evidence path must be a non-empty string")
    if any(ord(ch) < 32 for ch in value) or "\\" in value or ":" in value or value.startswith("/"):
        raise InvalidInput(where + ": evidence path must be a relative POSIX path")
    if any(part in ("", ".", "..") for part in value.split("/")):
        raise InvalidInput(where + ": evidence path must not contain empty, '.' or '..' parts")
    return value


def _reference(raw, where):
    """A file reference {path, sha256}; both may be null (incomplete, never PASS)."""
    if raw is None:
        return None
    _object(raw, REFERENCE_KEYS, REFERENCE_KEYS, where)
    path = raw["path"]
    if path is not None:
        path = _relative_path(path, where)
    return {"path": path, "sha256": _digest(raw["sha256"], where + " sha256", True)}


# ------------------------------------------------------------------- matrix

def parse_matrix(doc, pinned: bool = True):
    _object(doc, MATRIX_KEYS, MATRIX_KEYS, "matrix")
    _schema_version(doc, "matrix")
    _text(doc["title"], "matrix title")

    raw_dims = _object(doc["dimensions"], DIMENSIONS, DIMENSIONS, "dimensions")
    values = {}
    for dim in DIMENSIONS:
        raw = raw_dims[dim]
        if not isinstance(raw, list) or not raw:
            raise InvalidInput("dimension " + dim + " must be a non-empty list")
        items = [_text(item, "dimension " + dim) for item in raw]
        if len(set(items)) != len(items):
            raise InvalidInput("dimension " + dim + " has duplicate values")
        values[dim] = frozenset(items)
        if pinned and values[dim] != PINNED_DIMENSIONS[dim]:
            raise InvalidInput("dimension " + dim + " differs from the pinned platform values")

    raw_scenarios = doc["scenarios"]
    if not isinstance(raw_scenarios, list) or not raw_scenarios:
        raise InvalidInput("scenarios must be a non-empty list")
    scenarios = {}
    for index, raw in enumerate(raw_scenarios):
        where = "scenario " + str(index)
        _object(raw, SCENARIO_KEYS, SCENARIO_KEYS - {"window_modes"}, where)
        sid = _identifier(raw["id"], where)
        if sid in scenarios:
            raise InvalidInput("duplicate scenario id")
        modes = None
        if "window_modes" in raw:
            raw_modes = raw["window_modes"]
            if not isinstance(raw_modes, list) or not raw_modes:
                raise InvalidInput(where + ": window_modes must be a non-empty list")
            items = [_text(item, where + " window_modes") for item in raw_modes]
            if len(set(items)) != len(items) or not set(items) <= values["window_mode"]:
                raise InvalidInput(where + ": window_modes must be unique window_mode values")
            modes = frozenset(items)
        required = _flag(raw["required"], where + " required")
        scenarios[sid] = {
            "title": _text(raw["title"], where + " title"),
            "source": _text(raw["source"], where + " source"),
            "required": required,
            "window_modes": modes,
        }
    if pinned:
        required_ids = {sid for sid, item in scenarios.items() if item["required"]}
        optional_ids = {sid for sid, item in scenarios.items() if not item["required"]}
        if required_ids != PINNED_REQUIRED_SCENARIOS or optional_ids != PINNED_OPTIONAL_SCENARIOS:
            raise InvalidInput("scenario set differs from the pinned required set")
    if not any(item["required"] for item in scenarios.values()):
        raise InvalidInput("matrix has no required scenario")

    raw_combos = doc["combinations"]
    if not isinstance(raw_combos, list) or not raw_combos:
        raise InvalidInput("combinations must be a non-empty list")
    combinations = {}
    for index, raw in enumerate(raw_combos):
        where = "combination " + str(index)
        _object(raw, COMBINATION_KEYS, COMBINATION_KEYS, where)
        cid = _identifier(raw["id"], where)
        if cid in combinations:
            raise InvalidInput("duplicate combination id")
        entry = {"id": cid}
        for dim in DIMENSIONS:
            value = _text(raw[dim], where + " " + dim)
            if value not in values[dim]:
                raise InvalidInput(where + ": " + dim + " value is not in dimensions")
            entry[dim] = value
        status = raw["status"]
        if not isinstance(status, str) or status not in DECLARED_STATUSES:
            raise InvalidInput(where + ": declared status must be BLOCKED or NOT_RUN")
        entry["status"] = status
        entry["claimed"] = _flag(raw["claimed"], where + " claimed")
        entry["optional"] = _flag(raw["optional"], where + " optional")
        entry["reason"] = _text(raw["reason"], where + " reason")
        combinations[cid] = entry

    return {"scenarios": scenarios, "combinations": combinations}


# ------------------------------------------------------------------ results

def parse_results(doc, matrix):
    _object(doc, RESULTS_KEYS, RESULTS_KEYS, "results")
    _schema_version(doc, "results")
    raw_candidate = _object(doc["candidate"], CANDIDATE_KEYS, CANDIDATE_KEYS, "candidate")
    candidate = {
        "artifact_sha256": _digest(raw_candidate["artifact_sha256"], "candidate artifact_sha256"),
        "label": _text(raw_candidate["label"], "candidate label"),
        "feature_author": _text(raw_candidate["feature_author"], "candidate feature_author"),
        "world_aligned_content": _flag(raw_candidate["world_aligned_content"],
                                       "candidate world_aligned_content"),
    }

    raw_results = doc["results"]
    if not isinstance(raw_results, list):
        raise InvalidInput("results must be a list")
    seen = set()
    entries = []
    for index, raw in enumerate(raw_results):
        where = "result " + str(index)
        _object(raw, RESULT_KEYS, RESULT_KEYS, where)
        cid = _identifier(raw["combination"], where)
        sid = _identifier(raw["scenario"], where)
        if cid not in matrix["combinations"]:
            raise InvalidInput(where + ": unknown combination")
        if sid not in matrix["scenarios"]:
            raise InvalidInput(where + ": unknown scenario")
        if (cid, sid) in seen:
            raise InvalidInput(where + ": duplicate result for the same combination and scenario")
        seen.add((cid, sid))
        status = raw["status"]
        if not isinstance(status, str) or status not in RESULT_STATUSES:
            raise InvalidInput(where + ": unknown status")
        entries.append({
            "combination": cid,
            "scenario": sid,
            "status": status,
            "artifact_sha256": _digest(raw["artifact_sha256"], where + " artifact_sha256", True),
            "author": _text(raw["author"], where + " author", True),
            "evidence": _reference(raw["evidence"], where + " evidence"),
            "approval": _reference(raw["approval"], where + " approval"),
        })
    return candidate, entries


# ------------------------------------------------------------- record checks

def _is_link(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(path, "is_junction", None)
    return bool(is_junction and is_junction())


def open_reference(results_dir: Path, relative: str, expected_sha256: str):
    """Return (reason, data). reason is None when the file is valid."""
    current = results_dir
    for part in relative.split("/"):
        current = current / part
        if _is_link(current):
            return "path crosses a symlink or junction", None
    if not current.is_file():
        return "file missing", None
    try:
        if not current.resolve(strict=True).is_relative_to(results_dir.resolve()):
            return "path resolves outside the results directory", None
        # Read at most one byte past the limit, so an oversized file is never loaded whole.
        with current.open("rb") as handle:
            data = handle.read(MAX_RECORD_BYTES + 1)
    except OSError:
        return "file unreadable", None
    if len(data) > MAX_RECORD_BYTES:
        return "file too large", None
    if hashlib.sha256(data).hexdigest() != expected_sha256:
        return "sha256 does not match the file", None
    return None, data


def _norm(name: str) -> str:
    return name.strip().casefold()


def _exact_fields(record, keys):
    if not isinstance(record, dict) or set(record) != set(keys):
        return "record fields do not match the required set"
    return None


def _profile_reason(profile, combination):
    """The profile must state exactly the matrix dimensions and equal the named row."""
    if not isinstance(profile, dict) or set(profile) != set(DIMENSIONS):
        return "evidence profile must state exactly the matrix dimensions"
    for dim in DIMENSIONS:
        if profile[dim] != combination[dim]:
            return "evidence profile " + dim + " differs from the matrix combination"
        if combination[dim].startswith(PLACEHOLDER_PREFIX):
            return "evidence profile " + dim + " is a placeholder (profile data missing)"
    return None


def validate_evidence(record, entry, candidate, combination):
    reason = _exact_fields(record, EVIDENCE_KEYS)
    if reason:
        return reason
    if type(record["schema_version"]) is not int or record["schema_version"] != SCHEMA_VERSION:
        return "unsupported record schema_version"
    if record["artifact_sha256"] != candidate["artifact_sha256"]:
        return "evidence names a different artifact"
    if record["combination"] != entry["combination"]:
        return "evidence names a different combination"
    if record["scenario"] != entry["scenario"]:
        return "evidence names a different scenario"
    if not isinstance(record["author"], str) or record["author"] != entry["author"]:
        return "evidence author differs from the run entry"
    reason = _profile_reason(record["profile"], combination)
    if reason:
        return reason
    if record["outcome"] != "PASS":
        return "evidence outcome is not PASS"
    assertions = record["assertions"]
    if not isinstance(assertions, list) or not assertions:
        return "evidence has no assertions"
    for item in assertions:
        if _exact_fields(item, ASSERTION_KEYS) or not isinstance(item["name"], str) \
                or not item["name"].strip() or item["result"] != "PASS":
            return "evidence assertion is malformed or not PASS"
    return None


def validate_approval(record, entry, candidate, evidence_sha256):
    reason = _exact_fields(record, APPROVAL_KEYS)
    if reason:
        return reason
    if type(record["schema_version"]) is not int or record["schema_version"] != SCHEMA_VERSION:
        return "unsupported record schema_version"
    if record["artifact_sha256"] != candidate["artifact_sha256"]:
        return "approval names a different artifact"
    if record["evidence_sha256"] != evidence_sha256:
        return "approval names a different evidence digest"
    if record["verdict"] == "REJECTED":
        return "approval verdict is REJECTED"
    if record["verdict"] != "APPROVED":
        return "approval verdict is not APPROVED"
    reviewer = record["reviewer"]
    if not isinstance(reviewer, str) or not reviewer.strip():
        return "approval reviewer missing"
    if _norm(reviewer) == _norm(entry["author"]):
        return "reviewer is the run author"
    if _norm(reviewer) == _norm(candidate["feature_author"]):
        return "reviewer is the feature author"
    return None


def check_pass(entry, candidate, combination, results_dir):
    """Return None when a PASS entry is backed, otherwise the reason it is not."""
    if entry["artifact_sha256"] != candidate["artifact_sha256"]:
        return "artifact digest missing or different from the candidate"
    if entry["author"] is None:
        return "run author missing"
    evidence, approval = entry["evidence"], entry["approval"]
    if evidence is None or evidence["path"] is None or evidence["sha256"] is None:
        return "evidence reference incomplete"
    if approval is None or approval["path"] is None or approval["sha256"] is None:
        return "approval reference incomplete"

    reason, data = open_reference(results_dir, evidence["path"], evidence["sha256"])
    if reason:
        return "evidence: " + reason
    try:
        record = parse_json_bytes(data, "evidence record")
    except InvalidInput as exc:
        return "evidence: " + str(exc)
    reason = validate_evidence(record, entry, candidate, combination)
    if reason:
        return "evidence: " + reason

    reason, data = open_reference(results_dir, approval["path"], approval["sha256"])
    if reason:
        return "approval: " + reason
    try:
        record = parse_json_bytes(data, "approval record")
    except InvalidInput as exc:
        return "approval: " + str(exc)
    reason = validate_approval(record, entry, candidate, evidence["sha256"])
    if reason:
        return "approval: " + reason
    return None


# ---------------------------------------------------------------- summary

def _applies(sid, scenario, combination, candidate) -> bool:
    if not scenario["required"]:
        flag = CONDITIONAL_SCENARIOS.get(sid)
        if flag is None or candidate is None or not candidate[flag]:
            return False
    modes = scenario["window_modes"]
    return modes is None or combination["window_mode"] in modes


def summarize(matrix, candidate, entries, results_dir, matrix_sha256, pinned):
    accepted = set()
    unbacked_passes = []
    for entry in entries:
        if entry["status"] != "PASS":
            continue
        reason = check_pass(entry, candidate, matrix["combinations"][entry["combination"]],
                            results_dir)
        if reason is None:
            accepted.add((entry["combination"], entry["scenario"]))
        else:
            unbacked_passes.append({"combination": entry["combination"],
                                    "scenario": entry["scenario"], "reason": reason})

    combinations_out = []
    claimable = []
    claimed = []
    unbacked_claims = []
    for cid in sorted(matrix["combinations"]):
        combination = matrix["combinations"][cid]
        required = [sid for sid in sorted(matrix["scenarios"])
                    if _applies(sid, matrix["scenarios"][sid], combination, candidate)]
        missing = [sid for sid in required if (cid, sid) not in accepted]
        placeholders = [dim for dim in DIMENSIONS if combination[dim].startswith(PLACEHOLDER_PREFIX)]
        is_claimable = (bool(required) and not missing and not placeholders
                        and combination["status"] != "BLOCKED")
        if is_claimable:
            claimable.append(cid)
        if combination["claimed"]:
            claimed.append(cid)
            if not is_claimable:
                unbacked_claims.append(cid)
        combinations_out.append({
            "id": cid,
            "declared_status": combination["status"],
            "claimed": combination["claimed"],
            "claimable": is_claimable,
            "required_scenarios": len(required),
            "accepted_passes": len(required) - len(missing),
            "missing": missing,
            "placeholder_dimensions": placeholders,
        })

    unbacked_passes.sort(key=lambda item: (item["combination"], item["scenario"]))
    exit_code = EXIT_UNBACKED if (unbacked_passes or unbacked_claims) else EXIT_OK
    return {
        "schema_version": SCHEMA_VERSION,
        "valid": True,
        "matrix_sha256": matrix_sha256,
        "matrix_pinned": pinned,
        "identity_limitation": IDENTITY_LIMITATION,
        "candidate": candidate,
        "results_recorded": len(entries),
        "accepted_passes": len(accepted),
        "unbacked_passes": unbacked_passes,
        "claimed": claimed,
        "claimable": claimable,
        "unbacked_claims": unbacked_claims,
        "combinations": combinations_out,
        "exit_code": exit_code,
    }


def _invalid(message):
    return EXIT_INVALID, {"schema_version": SCHEMA_VERSION, "valid": False,
                          "error": message, "exit_code": EXIT_INVALID}


def run(matrix_path: Path, results_path: Path | None = None, *, pinned: bool = True):
    """Validate inputs and return (exit_code, summary). Never raises for input.

    pinned=True is the only mode the CLI uses. pinned=False exists for the unit
    tests, which supply fixture matrices; it is not exposed on the command line.
    """
    try:
        matrix_bytes = read_limited(matrix_path, "matrix", MAX_MATRIX_BYTES)
        matrix_sha256 = hashlib.sha256(matrix_bytes).hexdigest()
        if pinned and matrix_sha256 != PINNED_MATRIX_SHA256:
            raise InvalidInput("matrix digest does not match the pinned committed matrix")
        matrix = parse_matrix(parse_json_bytes(matrix_bytes, "matrix"), pinned=pinned)
        if results_path is None:
            candidate, entries, results_dir = None, [], None
        else:
            results_bytes = read_limited(results_path, "results", MAX_RESULTS_BYTES)
            candidate, entries = parse_results(parse_json_bytes(results_bytes, "results"), matrix)
            results_dir = results_path.resolve().parent
        summary = summarize(matrix, candidate, entries, results_dir, matrix_sha256, pinned)
    except InvalidInput as exc:
        return _invalid(str(exc))
    except Exception:  # defensive: malformed input must never produce a traceback
        return _invalid("input could not be evaluated")
    return summary["exit_code"], summary


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description="Check the approved-host game QA matrix against evidence. "
                    "The committed matrix is always used.")
    parser.add_argument("--results", type=Path, default=None,
                        help="results JSON file; evidence paths resolve inside its directory")
    args = parser.parse_args(argv)
    code, summary = run(DEFAULT_MATRIX, args.results, pinned=True)
    print(json.dumps(summary, sort_keys=True, indent=2))
    return code


if __name__ == "__main__":
    sys.exit(main())
