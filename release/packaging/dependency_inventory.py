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
from pathlib import Path, PurePosixPath
from urllib.parse import urlsplit


MODULES_FILE = "build/ci/foundation/go-modules.txt"
TOOLCHAIN_FILE = "build/toolchains/toolchain-lock.json"
NOTICE_FILES = ("build/toolchains/NOTICE-A.md", "LICENSE")
GO_REQUIRE = re.compile(r"^\s*([^\s()]+)\s+(v[^\s]+)(?:\s+//\s*indirect)?\s*$")
LOCAL_REPLACE = re.compile(r"^replace\s+([^\s]+)(?:\s+[^\s]+)?\s+=>\s+([^\s]+)\s*$")
GO_SUM_LINE = re.compile(r"^(\S+)\s+(\S+)\s+(h1:[A-Za-z0-9+/]+={0,2})$")
ACTION_USE = re.compile(r"^\s*uses:\s*([^@\s]+)@([0-9a-f]{40})\s*(?:#\s*(.*))?$")
NATIVE_README_REL = "tests/security/release/tuf/testdata/README.md"
NATIVE_TUF_CMAKE_PATHS = ("tests/security/standalone/native_tuf/CMakeLists.txt",
                          "tests/security/standalone/native_tuf/state/CMakeLists.txt")
NATIVE_QA_CMAKE = "client/provisioner/native-qa/CMakeLists.txt"
NATIVE_QA_LOCK = "client/provisioner/native-qa/dependency-lock.json"
NATIVE_QA_CONSUMER = "native QA helper (client/provisioner/native-qa)"
NATIVE_QA_LOCK_READ = re.compile(
    r'(?im)^[ \t]*file\s*\(\s*READ\s+"\$\{CMAKE_CURRENT_SOURCE_DIR\}/dependency-lock\.json"\s+\w+\s*\)')
NATIVE_QA_ARCHIVE_NAMES = {"libsodium": "libsodium-1.0.22-msvc.zip", "nlohmann_json": "json.tar.xz"}
CMAKE_BRACKET_OPEN = re.compile(r"#\[(=*)\[")
CMAKE_BRACKET_ARGUMENT = re.compile(r"\[(=*)\[")
URL_HOST = re.compile(r"[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?(?:\.[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?)*")
SODIUM_VERSION = "1.0.22"
NLOHMANN_VERSION = "3.12.0"
HEX_SHA256 = re.compile(r"[0-9a-f]{64}")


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


def cmake_active_text(text: str) -> str:
    """Return CMake text without comments and bracket arguments; quoted arguments are kept verbatim."""
    out: list[str] = []
    pos, length, in_quote = 0, len(text), False
    while pos < length:
        char = text[pos]
        if in_quote:
            # A quoted argument spanning lines must never put its text at a command position.
            out.append(" " if char == "\n" else char)
            if char == "\\" and pos + 1 < length:
                out.append(text[pos + 1])
                pos += 2
                continue
            if char == '"':
                in_quote = False
            pos += 1
        elif char == '"':
            in_quote = True
            out.append(char)
            pos += 1
        elif char == "[" and (bracket := CMAKE_BRACKET_ARGUMENT.match(text, pos)):
            end = text.find("]" + bracket.group(1) + "]", bracket.end())
            if end < 0:
                raise InventoryError("unterminated CMake bracket argument")
            pos = end + len(bracket.group(1)) + 2
            out.append(" ")
        elif char == "#":
            bracket = CMAKE_BRACKET_OPEN.match(text, pos)
            if bracket:
                close = "]" + bracket.group(1) + "]"
                end = text.find(close, bracket.end())
                if end < 0:
                    raise InventoryError("unterminated CMake bracket comment")
                pos = end + len(close)
                out.append(" ")
            else:
                end = text.find("\n", pos)
                pos = length if end < 0 else end
        else:
            out.append(char)
            pos += 1
    return "".join(out)


def fetchcontent_pin(root: Path, relative: str, name: str = "nlohmann_json") -> dict:
    """Return the URL and URL_HASH of one active FetchContent_Declare block, read from the same block."""
    text = require_file(root, relative).read_text(encoding="utf-8")
    active = cmake_active_text(text)
    blocks = re.findall(r"(?im)^[ \t]*FetchContent_Declare\s*\(\s*" + re.escape(name) + r"\b([^)]*)\)", active)
    if len(blocks) != 1:
        raise InventoryError(f"tracked {name} FetchContent_Declare block missing or duplicated: {relative}")
    urls = re.findall(r"^[ \t]*URL[ \t]+(\S+)[ \t]*$", blocks[0], re.MULTILINE)
    hashes = re.findall(r"\bURL_HASH[ \t]+SHA256=(\S+)", blocks[0])
    if len(urls) != 1 or len(hashes) != 1:
        raise InventoryError(f"tracked {name} URL or URL_HASH missing or duplicated in FetchContent_Declare: {relative}")
    if not HEX_SHA256.fullmatch(hashes[0]):
        raise InventoryError(f"malformed tracked URL_HASH for {name} in {relative}")
    return {"path": relative, "sha256": hashes[0], "url": urls[0]}


def native_qa_text(lock: dict, key: str, field: str, version: str) -> str:
    entry = lock.get(key)
    if not isinstance(entry, dict):
        raise InventoryError(f"native QA lock lacks {key} entry: {NATIVE_QA_LOCK}")
    if entry.get("version") != version:
        raise InventoryError(f"native QA pin version mismatch for {key} in {NATIVE_QA_LOCK}")
    value = entry.get(field)
    if not isinstance(value, str) or not value:
        raise InventoryError(f"malformed native QA pin {key}.{field} in {NATIVE_QA_LOCK}")
    return value


def native_qa_digest(lock: dict, key: str, field: str, version: str) -> str:
    value = native_qa_text(lock, key, field, version)
    if not HEX_SHA256.fullmatch(value):
        raise InventoryError(f"malformed native QA pin {key}.{field} in {NATIVE_QA_LOCK}")
    return value


def native_qa_archive_url(lock: dict, key: str, version: str) -> str:
    value = native_qa_text(lock, key, "archive", version)
    expected = NATIVE_QA_ARCHIVE_NAMES[key]
    try:
        parts = urlsplit(value)
    except ValueError as exc:
        raise InventoryError(f"malformed native QA pin {key}.archive in {NATIVE_QA_LOCK}") from exc
    if (parts.scheme != "https" or not URL_HOST.fullmatch(parts.netloc) or parts.query or parts.fragment
            or PurePosixPath(parts.path).name != expected):
        raise InventoryError(f"malformed native QA pin {key}.archive in {NATIVE_QA_LOCK}: expected an https URL for {expected}")
    return value


def native_qa_helper_inputs(root: Path, tuf_sodium_source: str, tuf_sodium_static: str,
                            tuf_sodium_license_digest: str,
                            tuf_nlohmann_pins: list[dict]) -> tuple[list[dict], bool]:
    cmake_text = require_file(root, NATIVE_QA_CMAKE).read_text(encoding="utf-8")
    if not NATIVE_QA_LOCK_READ.search(cmake_active_text(cmake_text)):
        raise InventoryError(f"native QA CMake has no active read of its tracked lock: {NATIVE_QA_CMAKE}")
    lock_path = require_file(root, NATIVE_QA_LOCK)
    try:
        lock = json.loads(lock_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        raise InventoryError(f"malformed native QA lock: {NATIVE_QA_LOCK}") from exc
    if not isinstance(lock, dict):
        raise InventoryError(f"malformed native QA lock: {NATIVE_QA_LOCK}")
    sodium = lock.get("libsodium", {})
    sodium_license_name = sodium.get("license") if isinstance(sodium, dict) else None
    if not isinstance(sodium_license_name, str) or not sodium_license_name:
        sodium_license_name = "NOT_RECORDED_IN_TRACKED_FILE"
    sodium_url = native_qa_archive_url(lock, "libsodium", SODIUM_VERSION)
    sodium_archive = native_qa_digest(lock, "libsodium", "archive_sha256", SODIUM_VERSION)
    sodium_static = native_qa_digest(lock, "libsodium", "static_library_sha256", SODIUM_VERSION)
    nlohmann_url = native_qa_archive_url(lock, "nlohmann_json", NLOHMANN_VERSION)
    nlohmann_archive = native_qa_digest(lock, "nlohmann_json", "archive_sha256", NLOHMANN_VERSION)
    # Static libraries are comparable only when both consumers name the same source archive digest.
    # The native QA helper uses the upstream prebuilt MSVC archive; the test comparator builds from source.
    same_build = sodium_archive == tuf_sodium_source
    if same_build:
        if sodium_static != tuf_sodium_static:
            raise InventoryError(f"native QA libsodium {SODIUM_VERSION} static library pin disagrees with tracked pin: {NATIVE_QA_LOCK}")
        static_check = "PASS_SAME_SOURCE_ARCHIVE_MATCHES_TEST_COMPARATOR_PIN"
    else:
        static_check = "NOT_COMPARED_DIFFERENT_BUILD"
    for pin in tuf_nlohmann_pins:
        if pin["sha256"] != nlohmann_archive or pin["url"] != nlohmann_url:
            raise InventoryError(f"native QA nlohmann/json {NLOHMANN_VERSION} pin disagrees with tracked pin in {pin['path']}")
    records = [
        {"name": "libsodium", "version": SODIUM_VERSION, "consumer": NATIVE_QA_CONSUMER,
         "archive_url": sodium_url, "archive_kind": "upstream MSVC archive",
         "archive_sha256": sodium_archive, "static_library_sha256": sodium_static,
         "static_library_pin_check": static_check,
         "source_evidence": [NATIVE_QA_LOCK, NATIVE_QA_CMAKE],
         "license": {"name": sodium_license_name, "name_source": NATIVE_QA_LOCK,
                     "text_sha256": tuf_sodium_license_digest,
                     "text_sha256_source": NATIVE_README_REL}},
        {"name": "nlohmann/json", "version": NLOHMANN_VERSION, "consumer": NATIVE_QA_CONSUMER,
         "archive_url": nlohmann_url, "archive_kind": "upstream release archive",
         "archive_sha256": nlohmann_archive, "static_library_sha256": "NOT_TRACKED",
         "archive_pin_check": "PASS_MATCHES_TEST_TUF_URL_HASH",
         "source_evidence": [NATIVE_QA_LOCK, NATIVE_QA_CMAKE] + [pin["path"] for pin in tuf_nlohmann_pins],
         "license": {"name": "NOT_RECORDED_IN_TRACKED_FILE"}},
    ]
    return records, not same_build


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
    native_readme_rel = NATIVE_README_REL
    native_readme = require_file(root, native_readme_rel)
    readme_text = native_readme.read_text(encoding="utf-8")
    sodium_archive = re.search(r"source archive SHA-256 ([0-9a-f]{64})(?![0-9A-Za-z])", readme_text)
    sodium_library = re.search(r"static libsodium\.lib SHA-256 ([0-9a-f]{64})(?![0-9A-Za-z])", readme_text)
    sodium_license = re.search(r"upstream ISC license SHA-256 ([0-9a-f]{64})(?![0-9A-Za-z])", readme_text)
    if not (sodium_archive and sodium_library and sodium_license):
        raise InventoryError(f"tracked libsodium {SODIUM_VERSION} pins missing or malformed in {native_readme_rel}: "
                             "source archive, static library and license digests are required")
    json_hashes = [fetchcontent_pin(root, relative) for relative in NATIVE_TUF_CMAKE_PATHS]
    native_qa, native_qa_builds_differ = native_qa_helper_inputs(
        root, sodium_archive.group(1), sodium_library.group(1), sodium_license.group(1), json_hashes)
    native = [{"name": "libsodium", "version": SODIUM_VERSION, "scope": "test-only native TUF comparator",
               "source_evidence": native_readme_rel,
               "source_archive_sha256": sodium_archive.group(1),
               "static_library_sha256": sodium_library.group(1),
               "license": {"name": "ISC", "text_sha256": sodium_license.group(1)}},
              {"name": "nlohmann/json", "version": NLOHMANN_VERSION, "scope": "test-only native TUF fixture",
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
            "native_test_inputs": native, "native_qa_helper_inputs": native_qa,
            "tracked_notice_evidence": notices,
            "go_license_notices": go_license_notices,
            "gaps": ["license texts are not inventoried for pinned toolchain tools",
                     "20 of 21 copied Go license/notice files contain no explicit SPDX identifier; no identifier is inferred",
                     "hosted runner images are not pinned in the toolchain lock",
                     "native QA helper dependency license, notice and SBOM treatment is not decided",
                     "native QA nlohmann/json license is not recorded in any tracked file"]
                    + (["native QA and test-only consumers use different builds of libsodium 1.0.22; the static libraries are recorded separately and not compared"]
                       if native_qa_builds_differ else [])}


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
