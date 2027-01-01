#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only
"""The research baseline: repeats the shipped model's measurements, and holds a candidate against them.

research_baseline.json has the figures, where they come from, and what was tried without success. This script runs
eburklangopto-fit on the recordings (docs/DATASET_SOURCE.md says how to get them) and never changes the model.

  baseline.py check                  the same figures again? Exit code 1 if one differs by more than the tolerance
  baseline.py compare [-- OPTIONS]   a candidate against the baseline: OPTIONS go to the fitting tool (--set r0=0.0035,
                                     --topology net), or --tool names a build of a changed model. Exit code 1 if
                                     anything got worse. Training recordings only
      --final                        the test recordings too. Once, for a candidate that is finished: whoever chooses by
                                     these figures has no independent evidence left
  baseline.py write VERSION COMMIT   measures again and replaces the figures, after a change of the model was adopted

Options for all: --data DIR [data/converted], --tool FILE [build/eburklangopto-fit]. Only the standard library is used.
"""

import argparse
import json
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
FILE = pathlib.Path(__file__).with_name("research_baseline.json")
RUNS = {
    "bass_training": ["bass"],
    "training": ["eval", "--split", "train", "--seconds", "134.4"],
    "test": ["eval", "--split", "test", "--seconds", "61"],
}


def measure(tool, data, names, options=()):
    """The tool's figures for these runs."""
    figures = {}
    with tempfile.TemporaryDirectory() as folder:
        for name in names:
            out = pathlib.Path(folder) / f"{name}.json"
            command = [str(tool), str(data), *RUNS[name], *options, "--json", str(out)]
            done = subprocess.run(command, capture_output=True, text=True)
            if done.returncode != 0 or not out.exists():
                sys.exit(f"{' '.join(command)}\n{done.stdout[-500:]}{done.stderr}")
            figures[name] = json.loads(out.read_text())
    return figures


def differences(old, new, path=""):
    """(path, old, new, difference) of every number; None where one of them is missing."""
    if isinstance(old, dict) and isinstance(new, dict):
        for key in old | new:
            yield from differences(old.get(key), new.get(key), f"{path}/{key}")
    elif isinstance(old, list) and isinstance(new, list) and len(old) == len(new):
        for i, (a, b) in enumerate(zip(old, new)):
            yield from differences(a, b, f"{path}/{i}")
    elif isinstance(old, (int, float)) and isinstance(new, (int, float)):
        gap = abs(old - new)
        yield path, old, new, min(gap, 360.0 - gap) if "phase" in path else gap
    elif old != new:
        yield path, old, new, None


def check(baseline, figures):
    limits = baseline["numerical_tolerance"]
    wrong = count = 0
    for path, old, new, gap in differences(baseline["figures"], figures):
        count += 1
        if gap is None or gap > (limits["phase_degrees"] if "phase" in path else limits["other_figures"]):
            wrong += 1
            print(f"differs: {path}: {old} in the baseline, {new} now")
    print(f"{count} figures, {wrong} differ")
    return wrong


def judged(figures):
    """(group, name, error) of everything a candidate is judged by. All are errors: lower is better."""
    for name in ("training", "test"):
        if name not in figures:
            continue
        run = figures[name]
        yield "envelope_total_db", f"{name}: gain reduction over time, all", run["envelope_rms_db"]
        for kind, labels in (("timing", [f"attack {a}, release {r}" for a in (0, 0.5, 1) for r in (0, 0.5, 1)]),
                             ("threshold", ["0 dBu", "-10 dBu", "-20 dBu", "-30 dBu"]),
                             ("ratio", ["2", "6", "10"])):
            for label, value in zip(labels, run[f"envelope_rms_db_by_{kind}"], strict=True):
                yield "envelope_part_db", f"{name}: {kind} {label}", value
        yield "onsets_db", f"{name}: first 30 ms after onsets", run["onsets_db"]
        if name == "training":
            yield "steady_tones_db", "compression curve, steady tones", run["steady_tones_db"]
    for s in figures["bass_training"]["settings"]:
        where = f"bass, attack {s['attack_position']}, release {s['release_position']}"
        sizes = s["h2_h3_percent"]
        for h in (0, 1):
            yield "harmonic_percent", f"{where}: H{h + 2} size", abs(sizes["model"][h] - sizes["hardware"][h])
            yield "harmonic_percent", f"{where}: H{h + 2} size and phase", s["h2_h3_miss_percent"][h]
        yield "onsets_db", f"{where}: onsets", s["onsets_db"]
        yield "recovery_db", f"{where}: recovery", s["recovery_rms_db"]


def compare(baseline, figures):
    margins = baseline["judging"]["margins"]
    counts = {"better": 0, "worse": 0, "same": 0}
    before = {name: value for _, name, value in judged(baseline["figures"])}
    for group, name, now in judged(figures):
        if now is None:
            print(f"  N/A     {name}: the tool can't work it out for this candidate")
            continue
        change = now - before[name]
        verdict = "same" if abs(change) <= margins[group] else "better" if change < 0 else "worse"
        counts[verdict] += 1
        if verdict != "same":
            print(f"  {verdict:6}  {name:52} {before[name]:7.3f} -> {now:7.3f}")

    low, high = baseline["judging"]["slowest_release_seconds"]
    release = figures["training"]["slowest_release_seconds"]
    if release is None:
        print("  N/A     slowest release: the tool can't work it out for this candidate")
    elif not low <= release <= high:
        counts["worse"] += 1
        print(f"  worse   slowest release {release:.2f} s, outside {low} to {high} s")

    print(f"{counts['better']} better, {counts['worse']} worse, {counts['same']} the same")
    for line in baseline["judging"]["not_covered"]:
        print(f"Not covered: {line}")
    return counts["worse"]


def text(value, indent=0):
    """JSON with short things on one line, so that a change shows as a few lines in a comparison."""
    flat = json.dumps(value, ensure_ascii=False)
    if not isinstance(value, (dict, list)) or len(flat) + indent <= 130:
        return flat
    inner = " " * (indent + 2)
    if isinstance(value, dict):
        parts = [f"{json.dumps(k)}: {text(v, indent + 2)}" for k, v in value.items()]
        return "{\n" + ",\n".join(inner + p for p in parts) + "\n" + " " * indent + "}"
    return "[\n" + ",\n".join(inner + text(v, indent + 2) for v in value) + "\n" + " " * indent + "]"


def rounded(value):
    if isinstance(value, dict):
        return {k: rounded(v) for k, v in value.items()}
    if isinstance(value, list):
        return [rounded(v) for v in value]
    return float(f"{value:.8g}") if isinstance(value, float) else value


def main():
    arguments = sys.argv[1:]
    options = []
    if "--" in arguments:
        at = arguments.index("--")
        arguments, options = arguments[:at], arguments[at + 1:]

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("check", "compare", "write"))
    parser.add_argument("reference", nargs="*", help="write: version and commit")
    parser.add_argument("--data", type=pathlib.Path, default=ROOT / "data/converted")
    parser.add_argument("--tool", type=pathlib.Path, default=ROOT / "build/eburklangopto-fit")
    parser.add_argument("--final", action="store_true")
    args = parser.parse_args(arguments)

    if options and args.command != "compare":
        parser.error("options for the fitting tool go with compare only")
    if len(args.reference) != (2 if args.command == "write" else 0):
        parser.error("write needs a version and a commit; the others take neither")

    baseline = json.loads(FILE.read_text())

    if args.command == "compare":
        names = [n for n in RUNS if n != "test" or args.final]
        sys.exit(1 if compare(baseline, measure(args.tool, args.data, names, options)) else 0)

    figures = measure(args.tool, args.data, RUNS)
    if args.command == "check":
        sys.exit(1 if check(baseline, figures) else 0)

    baseline["reference"]["version"], baseline["reference"]["commit"] = args.reference
    baseline["figures"] = rounded(figures)
    FILE.write_text(text(baseline) + "\n")
    print(f"{FILE} written")


if __name__ == "__main__":
    main()
