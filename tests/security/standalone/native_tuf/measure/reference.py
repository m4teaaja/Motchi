"""Run deterministic test-only MOT-004 reference workloads on Windows x64."""

import argparse
import base64
import ctypes
from ctypes import wintypes
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import time

NOT_OBSERVABLE = "NOT_OBSERVABLE"
FILETIME = wintypes.FILETIME


class ProcessMemory(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD)] + [
        (field, ctypes.c_size_t)
        for field in ("PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage",
                      "QuotaPagedPoolUsage", "QuotaPeakNonPagedPoolUsage", "QuotaNonPagedPoolUsage",
                      "PagefileUsage", "PeakPagefileUsage")
    ]


def metrics_api():
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    times = kernel.GetProcessTimes
    times.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(FILETIME)] * 4
    times.restype = wintypes.BOOL
    memory = kernel.K32GetProcessMemoryInfo
    memory.argtypes = [wintypes.HANDLE, ctypes.POINTER(ProcessMemory), wintypes.DWORD]
    memory.restype = wintypes.BOOL
    return times, memory


def ticks(value):
    return value.dwHighDateTime * 2**32 + value.dwLowDateTime


def sha(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value, sort_keys=True, indent=2) + "\n", encoding="utf-8")


def case(name, mode="aggregate", keys=32, rotations=2, channel_keys=None, channel_invalid=None,
         time_invalid=None, channel_padding=0, time_padding=0, failure=""):
    channel_keys = keys if channel_keys is None else channel_keys
    return {"Name": name, "Mode": mode, "Keys": keys, "Rotations": rotations,
            "ChannelKeys": channel_keys, "ChannelInvalid": channel_keys - 2 if channel_invalid is None else channel_invalid,
            "TimestampInvalid": keys - 2 if time_invalid is None else time_invalid,
            "ChannelPadding": channel_padding, "TimestampPadding": time_padding, "Failure": failure}


def launch(command, request, environment, timings, evidence):
    with request.open("rb") as file:
        started = time.perf_counter_ns()
        with subprocess.Popen(command, stdin=file, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              env=environment, cwd=evidence) as process:
            try:
                stdout, stderr = process.communicate(timeout=30)
            except subprocess.TimeoutExpired:
                process.kill()
                stdout, stderr = process.communicate()
                raise RuntimeError(f"Child timed out: {command}, stdout={stdout!r}, stderr={stderr!r}")
            wall_ns = time.perf_counter_ns() - started
            if process.returncode != 0 or stderr:
                raise RuntimeError(f"Child {command} exited {process.returncode}: {stdout!r} {stderr!r}")
            times, memory = timings
            created, exited, kernel, user = FILETIME(), FILETIME(), FILETIME(), FILETIME()
            handle = int(process._handle)
            if not times(handle, ctypes.byref(created), ctypes.byref(exited), ctypes.byref(kernel), ctypes.byref(user)):
                raise ctypes.WinError(ctypes.get_last_error())
            footprint = ProcessMemory()
            footprint.cb = ctypes.sizeof(footprint)
            if not memory(handle, ctypes.byref(footprint), footprint.cb) or not footprint.PeakWorkingSetSize:
                raise RuntimeError(f"Could not read the completed process's peak working set: {ctypes.get_last_error()}")
    metrics = {"wall_ns": wall_ns, "cpu_ns": (ticks(kernel) + ticks(user)) * 100,
               "peak_working_set_bytes": footprint.PeakWorkingSetSize}
    return stdout, metrics


def stats(values):
    ordered = sorted(values)
    return {"median": statistics.median(ordered), "p95_nearest_rank": ordered[math.ceil(0.95 * len(ordered)) - 1],
            "max": ordered[-1]}


def agreement(spec, native, oracle):
    oracle = {k: v for k, v in oracle.items() if k != "oracleError"}
    if spec["Mode"] == "bounded":
        return native == oracle
    return {key: native.get(key) for key in oracle} == oracle


def clarify_result(spec, output):
    negative = spec["Failure"]
    expected = {"old-root": ("rotation", "signature"), "new-root": ("rotation", "signature"),
                "noncanonical": ("metadata", "metadata")}.get(negative, ("accepted", ""))
    return (output["stage"], output["error"]) == expected


def input_dimensions(path, mode):
    request = json.loads(path.read_bytes())
    if mode == "aggregate":
        rotations = request["rotations"]
        bundle = request["final"]["bundle"]
        roots = [r["rootBefore"] for r in rotations] + [r["bundle"]["Root"] for r in rotations]
        count = len(rotations)
    else:
        bundle = request["bundle"]
        roots = [request["rootBefore"]] if request.get("rootBefore") else []
        count = len(roots)
    roots = list(dict.fromkeys([*roots, bundle["Root"]]))
    signed = [json.loads(base64.b64decode(root, validate=True))["signed"] for root in roots]
    root_counts = [{name: len(role["keyids"]) for name, role in root["roles"].items()} for root in signed]
    delegations = json.loads(base64.b64decode(bundle["Targets"], validate=True))["signed"]["delegations"]
    channel_counts = {r["name"]: len(r["keyids"]) for r in delegations["roles"]}
    return {"rotations": count, "root_authorizations": root_counts, "channel_authorizations": channel_counts,
            "max_authorized_keys_per_role": max([*channel_counts.values(), *(n for root in root_counts for n in root.values())])}

def run(args):
    if args.samples < 20:
        raise ValueError("Reference protocol requires at least 20 processes per workload per implementation")
    out = args.output.resolve()
    out.mkdir()
    temp = out / "temp"
    temp.mkdir()
    env = os.environ | {"TEMP": str(temp), "TMP": str(temp)}
    for setting in ("MOTCHI_MOT004_REFERENCE_GENERATE", "MOTCHI_MOT004_REFERENCE_ORACLE",
                    "MOTCHI_NATIVE_TUF_AGGREGATE_EXE"):
        env.pop(setting, None)
    timings = metrics_api()
    native = args.native.resolve()
    oracle = args.oracle.resolve()
    binary_digest = {"native": sha(native), "go": sha(oracle)}

    def generate(directory, cases):
        directory.mkdir()
        write_json(directory / "cases.json", cases)
        process = subprocess.run([oracle, "-test.run=^TestMOT004ReferenceGenerate$"],
                                 cwd=out, env=env | {"MOTCHI_MOT004_REFERENCE_GENERATE": str(directory)},
                                 stdin=subprocess.DEVNULL, capture_output=True, timeout=60, check=False)
        (directory / "generate.log").write_bytes(process.stdout + process.stderr)
        process.check_returncode()

    def measure_native(spec, request):
        raw, metrics = launch([native, "--" + spec["Mode"]], request, env, timings, out)
        return json.loads(raw), raw, metrics

    def measure_go(spec, request):
        oracle_env = env | {"MOTCHI_MOT004_REFERENCE_ORACLE": spec["Mode"]}
        raw, metrics = launch([oracle, "-test.run=^TestMOT004ReferenceOracle$"], request, oracle_env, timings, out)
        prefix = b"MOT004_REFERENCE "
        line, = [line[len(prefix):] for line in raw.splitlines() if line.startswith(prefix)]
        return json.loads(line), raw, metrics

    exact = case("keys32-checks352-rotations2")
    pilots = out / "calibration"
    canonical_base = case("canonical-base", keys=3)
    signed_base = case("signed-base", time_invalid=29)
    pilot_specs = [canonical_base, signed_base]
    generate(pilots, pilot_specs)
    baselines = {spec["Name"]: measure_native(spec, pilots / (spec["Name"] + ".json"))[0]
                 for spec in pilot_specs}
    write_json(pilots / "observed.json", baselines)

    cases = [
        case("keys31", keys=31), exact, case("keys33", keys=33),
        case("checks351", channel_invalid=29), case("checks353", channel_keys=33),
        case("rotations1", rotations=1), case("rotations3", rotations=3),
        case("aggregate-late-threshold", keys=3),
        case("aggregate-old-root-shortfall", failure="old-root"),
        case("aggregate-new-root-shortfall", failure="new-root"),
        case("bounded-keys31", mode="bounded", keys=31, rotations=1),
        case("bounded-keys32", mode="bounded", rotations=1),
        case("bounded-keys33", mode="bounded", keys=33, rotations=1),
        case("bounded-late-threshold", mode="bounded", keys=3, rotations=1),
        case("bounded-old-root-shortfall", mode="bounded", rotations=1, failure="old-root"),
        case("bounded-new-root-shortfall", mode="bounded", rotations=1, failure="new-root"),
        case("bounded-noncanonical-key", mode="bounded", keys=3, rotations=0, failure="noncanonical"),
    ]

    requested = {"canonicalBytesProduced": 2**20, "signedBytesChecked": 16 * 2**20}
    targets = {}
    for stem, counter, base in (("canonical", "canonicalBytesProduced", canonical_base),
                                ("signed", "signedBytesChecked", signed_base)):
        initial = baselines[base["Name"]][counter]
        for offset in (-1, 0, 1):
            target = requested[counter] + offset
            name = f"{stem}-{target}"
            spec = base | {"Name": name}
            remaining = target - initial
            for attempt in range(4):
                if counter == "canonicalBytesProduced":
                    spec["ChannelPadding"] += remaining
                else:
                    # Each added channel byte contributes 32 checks. Timestamp uses 31.
                    timestamp = (-remaining) % 32
                    spec["ChannelPadding"] += (remaining - 31 * timestamp) // 32
                    spec["TimestampPadding"] += timestamp
                directory = pilots / f"{name}-{attempt}"
                generate(directory, [spec])
                result, _, _ = measure_native(spec, directory / (name + ".json"))
                write_json(directory / "observed.json", result)
                remaining = target - result[counter]
                if not remaining:
                    break
            if remaining:
                raise RuntimeError(f"Cannot reach exact {counter} target {target}: observed {result[counter]}")
            cases.append(spec)
            targets[name] = [(counter, target)]

    # All eleven role checks use 32 signatures. A byte on the first old-root
    # key is also canonicalized three times by key admission, while a byte on
    # its timestamp key is admitted once. Channel padding changes signed bytes.
    combined = case("combined-exact") | {"Combined": True, "RootKeyPadding": 0, "RootTimestampKeyPadding": 0}
    for attempt in range(4):
        directory = pilots / f"combined-{attempt}"
        generate(directory, [combined])
        result, _, _ = measure_native(combined, directory / "combined-exact.json")
        write_json(directory / "observed.json", result)
        canonical_gap = requested["canonicalBytesProduced"] - result["canonicalBytesProduced"]
        signed_gap = requested["signedBytesChecked"] - result["signedBytesChecked"]
        if not canonical_gap and not signed_gap:
            break
        signed_text, remainder = divmod(signed_gap, 32)
        if remainder or result["signatureChecks"] != 352:
            raise RuntimeError(f"Combined pilot did not reach the 352-check shape: {result}")
        root_padding, timestamp_key_padding = divmod(canonical_gap - signed_text, 3)
        combined["RootKeyPadding"] += root_padding
        combined["RootTimestampKeyPadding"] += timestamp_key_padding
        combined["ChannelPadding"] += signed_text - root_padding - timestamp_key_padding
    if canonical_gap or signed_gap:
        raise RuntimeError("Cannot reach both combined byte targets")
    cases.append(combined)
    targets["combined-exact"] = list(requested.items())
    requests = out / "requests"
    generate(requests, cases)
    evidence = {"binary_sha256": binary_digest, "samples_per_implementation": args.samples,
                "reference_only": True, "cold_new_process_not_empty_os_cache": True,
                "unavailable": {"go_verifier_internal_counters": NOT_OBSERVABLE,
                                "bounded_native_internal_work_counters": NOT_OBSERVABLE,
                                "allocation_totals": NOT_OBSERVABLE},
                "cases": {}}
    expected_checks = {"keys31": 341, "keys32-checks352-rotations2": 352, "keys33": 363,
                       "checks351": 351, "checks353": 353, "rotations1": 256, "rotations3": 448, "combined-exact": 352}
    mismatches = []
    with (out / "samples.jsonl").open("x", encoding="utf-8", buffering=1) as samples:
        for spec in cases:
            name = spec["Name"]
            request = requests / (name + ".json")
            dimensions = input_dimensions(request, spec["Mode"])
            if (dimensions["rotations"] != spec["Rotations"] or
                    dimensions["max_authorized_keys_per_role"] != max(spec["Keys"], spec["ChannelKeys"])):
                raise RuntimeError(f"{name}: input does not match the authorized-key and rotation specification")
            surfaces = {"native": [], "go": []}
            canonical_outputs = {}
            for run_index in range(args.samples):
                order = (("native", measure_native), ("go", measure_go))
                if run_index % 2:
                    order = tuple(reversed(order))
                results = {}
                for implementation, call in order:
                    result, raw, measured = call(spec, request)
                    entry = measured | {"case": name, "implementation": implementation, "sample": run_index + 1,
                                        "response": result, "stdout_sha256": hashlib.sha256(raw).hexdigest(),
                                        "stdout": raw.decode("utf-8")}
                    samples.write(json.dumps(entry, sort_keys=True) + "\n")
                    surfaces[implementation].append(measured)
                    previous = canonical_outputs.setdefault(implementation, result)
                    if result != previous:
                        mismatches.append({"case": name, "sample": run_index + 1, "implementation": implementation,
                                           "reason": "nondeterministic response"})
                    results[implementation] = result
                n, o = results["native"], results["go"]
                exact_counters = all(n[counter] == target for counter, target in targets.get(name, []))
                exact_checks = name not in expected_checks or n["signatureChecks"] == expected_checks[name]
                if not (agreement(spec, n, o) and clarify_result(spec, n) and clarify_result(spec, o)
                        and exact_counters and exact_checks):
                    mismatches.append({"case": name, "sample": run_index + 1, "reason": "oracle or expected workload mismatch",
                                       "native": n, "go": o})
            evidence["cases"][name] = {
                "specification": spec, "input_dimensions": dimensions, "request_sha256": sha(request), "request_bytes": request.stat().st_size,
                "native_output": canonical_outputs["native"], "go_output": canonical_outputs["go"],
                "statistics": {implementation: {metric: stats([sample[metric] for sample in values])
                                                for metric in values[0]}
                               for implementation, values in surfaces.items()},
            }
            evidence["mismatches"] = mismatches
            write_json(out / "summary.json", evidence)
            print(f"{name}: {args.samples} paired samples, {len(mismatches)} accumulated mismatches", flush=True)
    for impl in ("native", "go"):
        rows = [entry["statistics"][impl] for entry in evidence["cases"].values()]
        evidence.setdefault("workstation_reserve_ms", {})[impl] = {
            metric: {percentile: limit - max(row[metric][percentile] for row in rows) / 1e6
                     for percentile in ("p95_nearest_rank", "max")}
            for metric, limit in (("cpu_ns", 750), ("wall_ns", 1000))}
    if binary_digest != {"native": sha(native), "go": sha(oracle)}:
        raise RuntimeError("Measured executable bytes changed")
    write_json(out / "summary.json", evidence)
    return 1 if mismatches else 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", type=Path, required=True)
    parser.add_argument("--oracle", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--samples", type=int, default=20)
    raise SystemExit(run(parser.parse_args()))
