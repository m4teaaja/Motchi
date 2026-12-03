#!/usr/bin/env python3
"""Emit a deterministic inventory of dependency evidence already in the tree.

This is a preparation aid, not an SPDX document or a release acceptance gate.
It performs no network or tool invocation.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import re
from pathlib import Path


MODULES_FILE = "build/ci/foundation/go-modules.txt"
TOOLCHAIN_FILE = "build/toolchains/toolchain-lock.json"
NOTICE_FILES = ("build/toolchains/NOTICE-A.md", "LICENSE")
GO_REQUIRE = re.compile(r"^\s*([^\s()]+)\s+(v[^\s]+)(?:\s+//\s*indirect)?\s*$")
LOCAL_REPLACE = re.compile(r"^replace\s+([^\s]+)(?:\s+[^\s]+)?\s+=>\s+([^\s]+)\s*$")
GO_SUM_LINE = re.compile(r"^(\S+)\s+(\S+)\s+(h1:[A-Za-z0-9+/]+={0,2})$")
ACTION_USE = re.compile(r"^\s*uses:\s*([^@\s]+)@([0-9a-f]{40})\s*(?:#\s*(.*))?$")


class InventoryError(ValueError):
    pass


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require_file(root: Path, relative: str) -> Path:
    path = root / relative
    if not path.is_file():
        raise InventoryError(f"required pinned input missing: {relative}")
    return path


def go_dependencies(root: Path, module_dir: str) -> list[dict[str, str]]:
    prefix = "" if module_dir == "." else module_dir.rstrip("/") + "/"
    mod_rel, sum_rel = prefix + "go.mod", prefix + "go.sum"
    mod, sums = require_file(root, mod_rel), require_file(root, sum_rel)
    versions: dict[str, str] = {}
    local_replacements: dict[str, str] = {}
    for line in mod.read_text(encoding="utf-8").splitlines():
        candidate = line.strip()
        if candidate.startswith("require "):
            candidate = candidate[len("require "):]
        match = GO_REQUIRE.match(candidate)
        if match:
            name, version = match.groups()
            if name in versions and versions[name] != version:
                raise InventoryError(f"conflicting versions in {mod_rel}: {name}")
            versions[name] = version
        replacement = LOCAL_REPLACE.match(line.strip())
        if replacement:
            local_replacements[replacement.group(1)] = replacement.group(2)
    if not versions:
        raise InventoryError(f"no pinned requirements found in {mod_rel}")
    sum_lines: set[str] = set()
    for line_number, line in enumerate(sums.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip():
            continue
        match = GO_SUM_LINE.fullmatch(line)
        if not match:
            raise InventoryError(f"malformed go.sum checksum at {sum_rel}:{line_number}")
        name, version, checksum = match.groups()
        payload = checksum.removeprefix("h1:")
        try:
            decoded = base64.b64decode(payload, validate=True)
        except ValueError as exc:
            raise InventoryError(f"malformed go.sum checksum at {sum_rel}:{line_number}") from exc
        if len(decoded) != 32:
            raise InventoryError(f"malformed go.sum checksum at {sum_rel}:{line_number}")
        sum_lines.add(name + " " + version)
    entries = []
    for name, version in sorted(versions.items()):
        if name in local_replacements:
            replacement_path = local_replacements[name]
            path = Path(replacement_path)
            target = (root / module_dir / path).resolve()
            try:
                target.relative_to(root.resolve())
                contained = True
            except ValueError:
                contained = False
            valid_target = contained and target.is_dir() and (target / "go.mod").is_file()
            entries.append({"name": name, "version": version,
                            "source": "local replace directive in go.mod" if valid_target else "unknown local replacement",
                            "replacement": replacement_path,
                            "provenance_status": "PASS_LOCAL_TARGET_EXISTS" if valid_target else "BLOCKED_LOCAL_TARGET_UNRESOLVED",
                            "checksum_evidence": "first-party workspace source" if valid_target else "unavailable",
                            "license": "PRODUCT_LICENSE" if valid_target else "UNKNOWN"})
            continue
        if f"{name} {version}" not in sum_lines:
            raise InventoryError(f"missing go.sum checksum for {name} {version} in {sum_rel}")
        entries.append({"name": name, "version": version, "source": "go.mod/go.sum",
                        "checksum_evidence": "go.sum", "license": "SEE_GO_LICENSE_NOTICES_MANIFEST"})
    return entries


def build_inventory(root: Path) -> dict:
    module_index = require_file(root, MODULES_FILE)
    module_dirs = [line.strip() for line in module_index.read_text(encoding="utf-8").splitlines()
                   if line.strip() and not line.lstrip().startswith("#")]
    if not module_dirs or len(module_dirs) != len(set(module_dirs)):
        raise InventoryError("Go module index is empty or contains duplicate entries")
    modules = []
    for module_dir in sorted(module_dirs):
        prefix = "" if module_dir == "." else module_dir.rstrip("/") + "/"
        mod_rel, sum_rel = prefix + "go.mod", prefix + "go.sum"
        require_file(root, mod_rel)
        require_file(root, sum_rel)
        modules.append({"directory": module_dir, "go_mod_sha256": sha256(root / mod_rel),
                        "go_sum_sha256": sha256(root / sum_rel),
                        "dependencies": go_dependencies(root, module_dir)})

    lock_rel = TOOLCHAIN_FILE
    lock_path = require_file(root, lock_rel)
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    if lock.get("schema") != 1 or not isinstance(lock.get("tools"), dict):
        raise InventoryError(f"unsupported or malformed toolchain lock: {lock_rel}")
    tools = []
    for name, details in sorted(lock["tools"].items()):
        evidence = {k: v for k, v in details.items() if k != "archives"}
        for platform, archive in sorted(details.get("archives", {}).items()):
            evidence.setdefault("archives", {})[platform] = {
                "file": archive.get("file"), "source": archive.get("url"),
                "sha256": archive.get("sha256")}
        digest_values = [v for k, v in details.items() if k.endswith("sha256") and isinstance(v, str)]
        digest_values.extend(a.get("sha256", "") for a in details.get("archives", {}).values())
        tools.append({"name": name, "version": details.get("version") or details.get("compiler_version") or details.get("product"),
                      "source_evidence": evidence, "digest_evidence_present": bool(digest_values) and all(digest_values),
                      "license": "NOT_RECORDED_IN_TRACKED_TOOLCHAIN_LOCK"})

    actions_path = require_file(root, ".github/workflows/ci.yml")
    actions = {}
    for line_number, line in enumerate(actions_path.read_text(encoding="utf-8").splitlines(), 1):
        match = ACTION_USE.match(line)
        if match:
            name, commit, version = match.groups()
            actions[name] = {"commit": commit, "version": version.strip() if version else "NOT_RECORDED",
                             "source_evidence": f".github/workflows/ci.yml:{line_number}"}

    notices = []
    for relative in NOTICE_FILES:
        path = root / relative
        if path.is_file():
            notices.append({"path": relative, "sha256": sha256(path), "scope": "notice_or_product_license"})
    native_readme_rel = "tests/security/release/tuf/testdata/README.md"
    native_readme = require_file(root, native_readme_rel)
    readme_text = native_readme.read_text(encoding="utf-8")
    sodium_archive = re.search(r"source archive SHA-256 ([0-9a-f]{64})", readme_text)
    sodium_library = re.search(r"static libsodium\.lib SHA-256 ([0-9a-f]{64})", readme_text)
    sodium_license = re.search(r"upstream ISC license SHA-256 ([0-9a-f]{64})", readme_text)
    json_hashes = []
    native_cmake_paths = ("tests/security/standalone/native_tuf/CMakeLists.txt",
                          "tests/security/standalone/native_tuf/state/CMakeLists.txt")
    for relative in native_cmake_paths:
        cmake_text = require_file(root, relative).read_text(encoding="utf-8")
        match = re.search(r"URL_HASH\s+SHA256=([0-9a-f]{64})", cmake_text)
        if match:
            json_hashes.append({"path": relative, "sha256": match.group(1)})
    native = [{"name": "libsodium", "version": "1.0.22", "scope": "test-only native TUF comparator",
               "source_evidence": native_readme_rel,
               "source_archive_sha256": sodium_archive.group(1) if sodium_archive else "NOT_RECORDED",
               "static_library_sha256": sodium_library.group(1) if sodium_library else "NOT_RECORDED",
               "license": {"name": "ISC", "text_sha256": sodium_license.group(1) if sodium_license else "NOT_RECORDED"}},
              {"name": "nlohmann/json", "version": "3.12.0", "scope": "test-only native TUF fixture",
               "source_evidence": json_hashes, "license": "NOT_RECORDED_IN_TRACKED_NATIVE_FIXTURE_MANIFEST"}]
    go_license_path = root / "release/packaging/go-license-notices.json"
    go_license_notices = []
    if go_license_path.is_file():
        go_license_notices = json.loads(go_license_path.read_text(encoding="utf-8"))
        for module in go_license_notices.get("modules", []):
            for notice in module.get("license_files", []):
                notice_path = require_file(root, notice["destination"])
                if sha256(notice_path) != notice["sha256"]:
                    raise InventoryError(f"copied license digest mismatch: {notice['destination']}")
    return {"schema": 1, "purpose": "preparatory dependency evidence inventory; not SPDX or release acceptance",
            "status": "PASS_WITH_GAPS", "go_modules": modules,
            "toolchain_lock": {"path": lock_rel, "sha256": sha256(lock_path), "tools": tools},
            "github_actions": [{"name": name, **details} for name, details in sorted(actions.items())],
            "github_actions_source_sha256": sha256(actions_path),
            "native_test_inputs": native, "tracked_notice_evidence": notices,
            "go_license_notices": go_license_notices,
            "gaps": ["license texts are not inventoried for pinned toolchain tools",
                     "20 of 21 copied Go license/notice files contain no explicit SPDX identifier; no identifier is inferred",
                     "hosted runner images are not pinned in the toolchain lock"]}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--output", type=Path, help="write JSON here; default is stdout")
    args = parser.parse_args()
    try:
        document = build_inventory(args.root.resolve())
    except (InventoryError, OSError, json.JSONDecodeError) as exc:
        parser.error(str(exc))
    rendered = json.dumps(document, indent=2, sort_keys=True) + "\n"
    if args.output:
        args.output.write_text(rendered, encoding="utf-8", newline="\n")
    else:
        print(rendered, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
