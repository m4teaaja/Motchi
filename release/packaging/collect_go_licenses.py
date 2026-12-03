#!/usr/bin/env python3
"""Copy third-party Go license files only from checksum-verified local module zips."""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import re
import zipfile
from pathlib import Path

from release.packaging.dependency_inventory import build_inventory


SPDX = re.compile(rb"SPDX-License-Identifier:\s*([^\r\n*]+)")
LICENSE_NAME = re.compile(r"^(license|licence|copying|notice)(?:[._ -].*)?$", re.IGNORECASE)


def escape_go_path(value: str) -> str:
    return "".join("!" + char.lower() if char.isupper() else char for char in value)


def module_zip_hash(archive: zipfile.ZipFile) -> str:
    rows = []
    for name in archive.namelist():
        if name.endswith("/"):
            continue
        rows.append((name, hashlib.sha256(archive.read(name)).hexdigest()))
    rows.sort(key=lambda row: row[0])
    content = "".join(f"{digest}  {name}\n" for name, digest in rows).encode("utf-8")
    return "h1:" + base64.b64encode(hashlib.sha256(content).digest()).decode("ascii")


def go_sum_checksums(root: Path) -> dict[tuple[str, str], tuple[str, str]]:
    checksums = {}
    for module in build_inventory(root)["go_modules"]:
        relative = "go.sum" if module["directory"] == "." else module["directory"] + "/go.sum"
        for line in (root / relative).read_text(encoding="utf-8").splitlines():
            fields = line.split()
            if len(fields) == 3 and not fields[1].endswith("/go.mod"):
                checksums.setdefault((fields[0], fields[1]), (fields[2], relative))
    return checksums


def collect(root: Path, cache: Path) -> dict:
    inventory = build_inventory(root)
    checksums = go_sum_checksums(root)
    requirements = {}
    for module in inventory["go_modules"]:
        for dependency in module["dependencies"]:
            if dependency["source"] == "go.mod/go.sum":
                requirements[(dependency["name"], dependency["version"])] = dependency

    records = []
    for (name, version) in sorted(requirements):
        if (Path(name).is_absolute() or ".." in Path(name).parts or "\\" in name
                or Path(version).name != version or "/" in version or "\\" in version):
            records.append({"module": name, "version": version, "status": "BLOCKED",
                            "reason": "module path or version is unsafe", "license_files": []})
            continue
        escaped_name, escaped_version = escape_go_path(name), escape_go_path(version)
        sum_value = checksums.get((escaped_name, escaped_version)) or checksums.get((name, version))
        record = {"module": name, "version": version, "status": "BLOCKED", "license_files": []}
        if not sum_value:
            record["reason"] = "go.sum module checksum unavailable"
            records.append(record)
            continue
        expected, sum_path = sum_value
        record["go_sum_module_hash"] = expected
        record["go_sum_source"] = sum_path
        archive_rel = Path("cache") / "download" / escaped_name / "@v" / (escaped_version + ".zip")
        archive_path = cache / "cache" / "download" / escaped_name / "@v" / (escaped_version + ".zip")
        record["local_archive"] = archive_rel.as_posix()
        if not archive_path.is_file():
            record["reason"] = "local module archive not found"
            records.append(record)
            continue
        try:
            with zipfile.ZipFile(archive_path) as archive:
                actual = module_zip_hash(archive)
                record["module_cache_archive_hash"] = actual
                if actual != expected:
                    record["reason"] = "local module archive hash does not match go.sum"
                    records.append(record)
                    continue
                prefix = f"{escaped_name}@{escaped_version}/"
                candidates = []
                for member in sorted(archive.namelist()):
                    if not member.startswith(prefix) or member.endswith("/"):
                        continue
                    relative = member[len(prefix):]
                    if "/" not in relative and LICENSE_NAME.match(Path(relative).name):
                        candidates.append((relative, archive.read(member)))
                if not candidates:
                    record["reason"] = "no top-level license or notice file in verified module archive"
                    records.append(record)
                    continue
                for relative, contents in candidates:
                    destination = Path("release/packaging/licenses") / (escaped_name + "@" + escaped_version) / relative
                    destination_path = root / destination
                    destination_path.parent.mkdir(parents=True, exist_ok=True)
                    destination_path.write_bytes(contents)
                    declarations = sorted(set(match.decode("ascii").strip() for match in SPDX.findall(contents)))
                    record["license_files"].append({
                        "original_path": prefix + relative,
                        "destination": destination.as_posix(),
                        "sha256": hashlib.sha256(contents).hexdigest(),
                        "spdx_license_declaration": declarations[0] if len(declarations) == 1 else None})
                record["status"] = "PASS_VERIFIED_LICENSE_COPIED"
        except (OSError, zipfile.BadZipFile, RuntimeError) as exc:
            record["reason"] = f"local module archive unreadable: {type(exc).__name__}"
        records.append(record)
    return {"schema": 1, "purpose": "offline license notices copied from Go module archives verified against tracked go.sum",
            "status": "PASS_WITH_GAPS" if any(item["status"] != "PASS_VERIFIED_LICENSE_COPIED" for item in records) else "PASS",
            "module_count": len(records), "verified_module_count": sum(item["status"] == "PASS_VERIFIED_LICENSE_COPIED" for item in records),
            "blocked_module_count": sum(item["status"] != "PASS_VERIFIED_LICENSE_COPIED" for item in records),
            "modules": records}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument("--module-cache", type=Path, required=True, help="existing GOMODCACHE; no network access is used")
    parser.add_argument("--manifest", type=Path, default=Path(__file__).resolve().parent / "go-license-notices.json")
    args = parser.parse_args()
    manifest = collect(args.root.resolve(), args.module_cache.resolve())
    args.manifest.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    print(f"{manifest['status']}: {manifest['verified_module_count']}/{manifest['module_count']} cached module licenses verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
