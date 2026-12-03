#!/usr/bin/env python3
"""Emit a deterministic inventory of dependency evidence already in the tree.

This is a preparation aid, not an SPDX document or a release acceptance gate.
It performs no network or tool invocation.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path


MODULES_FILE = "build/ci/foundation/go-modules.txt"
TOOLCHAIN_FILE = "build/toolchains/toolchain-lock.json"
NOTICE_FILES = ("build/toolchains/NOTICE-A.md", "LICENSE")
GO_REQUIRE = re.compile(r"^\s*([^\s()]+)\s+(v[^\s]+)(?:\s+//\s*indirect)?\s*$")
LOCAL_REPLACE = re.compile(r"^([^\s]+)(?:\s+[^\s]+)?\s*=>\s*(?:\.{1,2})(?:/[^\s]+)?\s*$")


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
    local_replacements: set[str] = set()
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
        replacement_line = line.strip()
        if replacement_line.startswith("replace "):
            replacement_line = replacement_line[len("replace "):]
        replacement = LOCAL_REPLACE.match(replacement_line)
        if replacement:
            local_replacements.add(replacement.group(1))
    if not versions:
        raise InventoryError(f"no pinned requirements found in {mod_rel}")
    sum_lines = {line.split()[0:2][0] + " " + line.split()[0:2][1]
                 for line in sums.read_text(encoding="utf-8").splitlines() if len(line.split()) >= 3}
    entries = []
    for name, version in sorted(versions.items()):
        if name in local_replacements:
            entries.append({"name": name, "version": version, "source": "local replace directive in go.mod",
                            "checksum_evidence": "first-party workspace source", "license": "PRODUCT_LICENSE"})
            continue
        if f"{name} {version}" not in sum_lines:
            raise InventoryError(f"missing go.sum checksum for {name} {version} in {sum_rel}")
        entries.append({"name": name, "version": version, "source": "go.mod/go.sum",
                        "checksum_evidence": "go.sum", "license": "NOT_RECORDED_IN_TRACKED_MODULE_MANIFESTS"})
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

    notices = []
    for relative in NOTICE_FILES:
        path = root / relative
        if path.is_file():
            notices.append({"path": relative, "sha256": sha256(path), "scope": "notice_or_product_license"})
    native = [{"name": "libsodium", "version": "1.0.22", "scope": "test-only native TUF fixture",
               "source_evidence": "tests/security/standalone/native_tuf/CMakeLists.txt",
               "digest": "provided by caller and checked at configure time",
               "license": "NOT_RECORDED_IN_TRACKED_NATIVE_FIXTURE_MANIFEST"},
              {"name": "nlohmann/json", "version": "3.12.0", "scope": "test-only native TUF fixture",
               "source_evidence": "FetchContent URL in tests/security/standalone/native_tuf/CMakeLists.txt",
               "digest": "NOT_PINNED_BY_TRACKED_FETCHCONTENT_HASH", "license": "NOT_RECORDED_IN_TRACKED_NATIVE_FIXTURE_MANIFEST"}]
    return {"schema": 1, "purpose": "preparatory dependency evidence inventory; not SPDX or release acceptance",
            "status": "PASS_WITH_GAPS", "go_modules": modules,
            "toolchain_lock": {"path": lock_rel, "sha256": sha256(lock_path), "tools": tools},
            "native_test_inputs": native, "tracked_notice_evidence": notices,
            "gaps": ["third-party license texts are not inventoried for Go modules/toolchain tools",
                     "hosted runner images are not pinned in the toolchain lock",
                     "test-only native nlohmann/json archive has no tracked digest pin",
                     "native libsodium digest is supplied from external local evidence, not a tracked manifest"]}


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
