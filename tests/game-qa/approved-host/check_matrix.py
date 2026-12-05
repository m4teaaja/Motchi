#!/usr/bin/env python3
"""Check the approved-host game QA compatibility matrix against recorded results.

The matrix lists required scenarios and claimed combinations. A results file
records one cell per (combination, scenario). A cell counts as PASS only when
its artifact digest matches the candidate, a reviewer other than the author is
recorded, and its evidence file exists inside the results directory with the
recorded SHA-256. A combination is claimable only when every applicable
required scenario is an accepted PASS and no dimension is a placeholder.

This checker never runs a game. It uses only the standard library.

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

DIMENSIONS = ("os", "minecraft", "java", "launcher", "gpu", "window_mode", "monitors", "dpi_scaling", "channel")
PLACEHOLDER_VALUES = frozenset({"UNRECORDED"})
DECLARED_STATUSES = frozenset({"BLOCKED", "NOT_RUN"})
RESULT_STATUSES = frozenset({"PASS", "FAIL", "BLOCKED", "NOT_RUN"})

MATRIX_KEYS = frozenset({"schema_version", "title", "dimensions", "scenarios", "combinations"})
SCENARIO_KEYS = frozenset({"id", "title", "source", "required", "window_modes"})
COMBINATION_KEYS = frozenset(DIMENSIONS) | frozenset({"id", "status", "claimed", "optional", "reason"})
RESULTS_KEYS = frozenset({"schema_version", "candidate", "results"})
CANDIDATE_KEYS = frozenset({"artifact_sha256", "label"})
RESULT_KEYS = frozenset({"combination", "scenario", "status", "artifact_sha256", "author", "reviewer", "evidence"})
EVIDENCE_KEYS = frozenset({"path", "sha256"})

ID_PATTERN = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,63}")
HEX64 = re.compile(r"[0-9a-f]{64}")


class InvalidInput(Exception):
    """A structural problem in an input file. The checker exits with code 2."""


def _reject_duplicate_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise InvalidInput("duplicate key in JSON object: " + key)
        result[key] = value
    return result


def _reject_constant(name):
    raise InvalidInput("non-standard JSON constant: " + name)


def load_json(path: Path, label: str):
    try:
        text = path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError):
        raise InvalidInput("cannot read " + label + " file") from None
    try:
        return json.loads(text, object_pairs_hook=_reject_duplicate_keys, parse_constant=_reject_constant)
    except json.JSONDecodeError as exc:
        raise InvalidInput("malformed JSON in " + label + " at line " + str(exc.lineno)) from None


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


def parse_matrix(doc):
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

    raw_scenarios = doc["scenarios"]
    if not isinstance(raw_scenarios, list) or not raw_scenarios:
        raise InvalidInput("scenarios must be a non-empty list")
    scenarios = {}
    for index, raw in enumerate(raw_scenarios):
        where = "scenario " + str(index)
        _object(raw, SCENARIO_KEYS, SCENARIO_KEYS - {"window_modes"}, where)
        sid = _identifier(raw["id"], where)
        if sid in scenarios:
            raise InvalidInput("duplicate scenario id: " + sid)
        modes = None
        if "window_modes" in raw:
            raw_modes = raw["window_modes"]
            if not isinstance(raw_modes, list) or not raw_modes:
                raise InvalidInput(where + ": window_modes must be a non-empty list")
            items = [_text(item, where + " window_modes") for item in raw_modes]
            if len(set(items)) != len(items) or not set(items) <= values["window_mode"]:
                raise InvalidInput(where + ": window_modes must be unique window_mode values")
            modes = frozenset(items)
        scenarios[sid] = {
            "title": _text(raw["title"], where + " title"),
            "source": _text(raw["source"], where + " source"),
            "required": _flag(raw["required"], where + " required"),
            "window_modes": modes,
        }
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
            raise InvalidInput("duplicate combination id: " + cid)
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


def parse_results(doc, matrix):
    _object(doc, RESULTS_KEYS, RESULTS_KEYS, "results")
    _schema_version(doc, "results")
    raw_candidate = _object(doc["candidate"], CANDIDATE_KEYS, CANDIDATE_KEYS, "candidate")
    candidate = {
        "artifact_sha256": _digest(raw_candidate["artifact_sha256"], "candidate artifact_sha256"),
        "label": _text(raw_candidate["label"], "candidate label"),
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
        evidence = None
        if raw["evidence"] is not None:
            raw_evidence = _object(raw["evidence"], EVIDENCE_KEYS, EVIDENCE_KEYS, where + " evidence")
            path = raw_evidence["path"]
            if path is not None:
                path = _relative_path(path, where)
            evidence = {"path": path, "sha256": _digest(raw_evidence["sha256"], where + " evidence sha256", True)}
        entries.append({
            "combination": cid,
            "scenario": sid,
            "status": status,
            "artifact_sha256": _digest(raw["artifact_sha256"], where + " artifact_sha256", True),
            "author": _text(raw["author"], where + " author", True),
            "reviewer": _text(raw["reviewer"], where + " reviewer", True),
            "evidence": evidence,
        })
    return candidate, entries


def _is_link(path: Path) -> bool:
    if path.is_symlink():
        return True
    is_junction = getattr(path, "is_junction", None)
    return bool(is_junction and is_junction())


def check_evidence(results_dir: Path, relative: str, expected_sha256: str):
    """Return None when the evidence file is valid, otherwise a short reason."""
    current = results_dir
    for part in relative.split("/"):
        current = current / part
        if _is_link(current):
            return "evidence path crosses a symlink or junction"
    if not current.is_file():
        return "evidence file missing"
    try:
        inside = current.resolve(strict=True).is_relative_to(results_dir.resolve())
        digest = hashlib.sha256(current.read_bytes()).hexdigest()
    except OSError:
        return "evidence file unreadable"
    if not inside:
        return "evidence path resolves outside the results directory"
    if digest != expected_sha256:
        return "evidence sha256 does not match the file"
    return None


def _norm(name: str) -> str:
    return name.strip().casefold()


def check_pass(entry, candidate, results_dir):
    """Return None when a PASS cell is backed, otherwise the reason it is not."""
    if entry["artifact_sha256"] != candidate["artifact_sha256"]:
        return "artifact digest missing or different from the candidate"
    author, reviewer = entry["author"], entry["reviewer"]
    if author is None or reviewer is None:
        return "author or reviewer missing"
    if _norm(author) == _norm(reviewer):
        return "reviewer is the author"
    evidence = entry["evidence"]
    if evidence is None or evidence["path"] is None or evidence["sha256"] is None:
        return "evidence reference incomplete"
    return check_evidence(results_dir, evidence["path"], evidence["sha256"])


def _applies(scenario, combination) -> bool:
    if not scenario["required"]:
        return False
    modes = scenario["window_modes"]
    return modes is None or combination["window_mode"] in modes


def summarize(matrix, candidate, entries, results_dir):
    accepted = set()
    unbacked_passes = []
    for entry in entries:
        if entry["status"] != "PASS":
            continue
        reason = check_pass(entry, candidate, results_dir)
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
                    if _applies(matrix["scenarios"][sid], combination)]
        missing = [sid for sid in required if (cid, sid) not in accepted]
        placeholders = [dim for dim in DIMENSIONS if combination[dim] in PLACEHOLDER_VALUES]
        is_claimable = bool(required) and not missing and not placeholders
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


def run(matrix_path: Path, results_path: Path | None = None):
    """Validate inputs and return (exit_code, summary). Never raises for bad input."""
    try:
        matrix = parse_matrix(load_json(matrix_path, "matrix"))
        if results_path is None:
            candidate, entries, results_dir = None, [], None
        else:
            candidate, entries = parse_results(load_json(results_path, "results"), matrix)
            results_dir = results_path.resolve().parent
    except InvalidInput as exc:
        return EXIT_INVALID, {"schema_version": SCHEMA_VERSION, "valid": False,
                              "error": str(exc), "exit_code": EXIT_INVALID}
    summary = summarize(matrix, candidate, entries, results_dir)
    return summary["exit_code"], summary


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="Check the approved-host game QA matrix against results.")
    parser.add_argument("--matrix", type=Path, default=DEFAULT_MATRIX, help="matrix JSON file")
    parser.add_argument("--results", type=Path, default=None,
                        help="results JSON file; evidence paths resolve inside its directory")
    args = parser.parse_args(argv)
    code, summary = run(args.matrix, args.results)
    print(json.dumps(summary, sort_keys=True, indent=2))
    return code


if __name__ == "__main__":
    sys.exit(main())
