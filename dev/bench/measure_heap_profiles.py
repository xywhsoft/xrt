"""Compare heap options on a single host using the current amalgamation."""
import argparse
import csv
import json
import os
from pathlib import Path
import platform
from statistics import median
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
PROFILES = {
    "default": [],
    "cache256k": ["-DXRT_HEAP_CACHE_BYTES=262144"],
    "striped": ["-DXRT_MEM_STATS_STRIPED_CLASSES=1"],
}


def run(*args):
    return subprocess.check_output(args, text=True, timeout=180).splitlines()


def residency(exe, mode):
    rows = [{k: int(v) if k != "phase" else v for k, v in row.items()}
            for row in csv.DictReader(run(exe, *([mode] if mode else [])))]
    expected = ["peak1", "idle1", "peak2", "idle2"] * (8 if mode else 1) + ["exit", "trim"]
    if [r["phase"] for r in rows] != expected:
        raise RuntimeError("incomplete residency trace")
    end = rows[-1]
    if end["local_slots"] or end["live"] or end["span_bytes"] or end["backing_allocs"] != end["backing_frees"]:
        raise RuntimeError(f"retained blocks at exit: {end}")
    return rows


def measure(args, dest):
    report = dict(platform=platform.platform(), compiler=run(args.cc, "--version")[0],
                  rounds=args.rounds, smoke=args.smoke, profiles={})
    binaries = {}
    for name, options in PROFILES.items():
        item = report["profiles"][name] = dict(options=options, samples=[])
        for bench in ("residency", "transfer"):
            exe = dest / (name + bench + (".exe" if os.name == "nt" else ""))
            source = HERE / f"bench_heap_{bench}.c"
            run(args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", *options,
                source, "-o", exe, *([] if os.name == "nt" else ["-pthread", "-lm"]))
            if bench == "residency":
                item["single"] = residency(exe, "")
                item["handoff"] = residency(exe, "handoff")
            else:
                binaries[name] = exe
                sizes = run(args.size, exe)[1].split()[:3]
                item["bytes"] = dict(zip(("text", "data", "bss"), map(int, sizes)))
    for i in range(args.rounds + 1):
        for name in (reversed(binaries) if i % 2 else binaries):
            values = dict(line.split("=", 1) for line in
                          run(binaries[name], *(["smoke"] if args.smoke else [])))
            if not {"handoff", "stats_same", "stats_mixed", "p99_same", "p99_mixed"} <= values.keys():
                raise RuntimeError(f"incomplete transfer probe: {values}")
            if i:
                report["profiles"][name]["samples"].append({k: float(v) for k, v in values.items()})
    for name, item in report["profiles"].items():
        rows = item["samples"]
        item["median"] = {k: median(r[k] for r in rows) for k in rows[0]}
        print(name, item["handoff"][-2]["span_bytes"], item["bytes"], item["median"])
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--size", default="size", help="GNU-compatible size")
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--report", required=True, type=Path)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    with tempfile.TemporaryDirectory() as tmp:
        data = measure(args, Path(tmp))
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
