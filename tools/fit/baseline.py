#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only
"""The research baseline: repeats the shipped model's measurements, and holds a candidate against them.

research_baseline.json has the figures, where they come from, and what was tried without success. This script runs
eburklangopto-fit on the recordings (docs/DATASET_SOURCE.md says how to get them) and never changes the model.

  baseline.py check                  the same figures again? Exit code 0 if so, 1 if one differs by more than
                                     the tolerance
  baseline.py compare [-- OPTIONS]   a candidate against the baseline: OPTIONS go to the fitting tool (--set r0=0.0035,
                                     --topology net), or --tool names a build of a changed model
      --target NAME                  what the candidate is meant to improve, by the name compare prints (without
                                     "training: " or "test: "). May be given more than once
      --final                        the test recordings too, if the training recordings show the target improved and
                                     nothing worse. Once, for a candidate that is finished: whoever chooses by these
                                     figures has no independent evidence left. Needs a target
  baseline.py write VERSION COMMIT   measures again and replaces the figures, after a change of the model was adopted

A comparison ends with one outcome, and its exit code:

  IMPROVED    0  the target is better on the training and the test recordings, and nothing is worse: accepted
              6  the same, but PROVISIONAL: on the training recordings only, without a target, or for a target that the
                 test recordings can't show
  UNCHANGED   3  nothing worse, but the target (or, without one, anything at all) isn't better by more than its margin
  REGRESSED   1  something is worse by more than its margin
  INCOMPLETE  4  something couldn't be measured for this candidate. What could be is still shown
  INVALID     5  the figures can't be used: not finite, missing, doubled, or from other recordings

Options for all: --data DIR [data/converted], --tool FILE [build/eburklangopto-fit]. Only the standard library is used.
Tests, without recordings: Tests/tools/baseline_tests.py.
"""

import argparse
import collections
import json
import math
import pathlib
import re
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


TRAINING = ("bass_training", "training")
EXIT = {"REGRESSED": 1, "UNCHANGED": 3, "INCOMPLETE": 4, "INVALID": 5, "IMPROVED": 6}  # 0: improved and confirmed

# What the figures look like. "error": zero or more; "degrees": -180 to 180; "number": anything finite.
TIMINGS = [(attack, release) for attack in (0, 0.5, 1) for release in (0, 0.5, 1)]
THRESHOLDS = ("0 dBu", "-10 dBu", "-20 dBu", "-30 dBu")
RATIOS = ("2", "6", "10")
SWEEP_HZ = (30, 40, 50, 60, 80, 100, 130)
WHO = ("hardware", "model", "model_gain_held")
EVALUATION = {"constants": "constants", "envelope_rms_db": "error",
              "envelope_rms_db_by_timing": ["error"] * len(TIMINGS),
              "envelope_rms_db_by_threshold": ["error"] * len(THRESHOLDS),
              "envelope_rms_db_by_ratio": ["error"] * len(RATIOS), "onsets_db": "error", "steady_tones_db": "error",
              "slowest_release_seconds": "error"}
HARMONICS = {"percent": ["error"] * 2, "phase_degrees": ["degrees"] * 2}
BASS_SETTING = {"attack_position": "number", "release_position": "number",
                "h2_h3_percent": {who: ["error"] * 2 for who in WHO}, "h2_h3_phase_error_degrees": ["degrees"] * 2,
                "h2_h3_miss_percent": ["error"] * 2, "gain_movement_db": "error", "onsets_db": "error",
                "recovery_rms_db": "error", "recovery_mean_db": "number",
                "by_frequency": [{"hz": "number", **{who: HARMONICS for who in WHO}}] * len(SWEEP_HZ)}
MARGINS = {group: "error" for group in ("envelope_total_db", "envelope_part_db", "onsets_db", "steady_tones_db",
                                        "harmonic_percent", "recovery_db")}

Measurement = collections.namedtuple("Measurement", "name before now verdict")
Judgement = collections.namedtuple("Judgement", "outcome confirmed measurements notes")


class Invalid(Exception):
    """Figures that can't be used, with every reason found."""

    def __init__(self, problems):
        super().__init__("\n".join([problems] if isinstance(problems, str) else problems))


def parse(text, name):
    """JSON as the tool and this script write it. Numbers that aren't finite, and doubled names, are refused."""
    def once(pairs):
        for key, count in collections.Counter(key for key, _ in pairs).items():
            if count > 1:
                raise Invalid(f"{name}: {key} is there {count} times")
        return dict(pairs)

    # C++ writes nan and inf, which JSON doesn't have. As numbers they can be reported with their place.
    text = re.sub(r'(?<![\w"])-?nan\b', "NaN", text, flags=re.IGNORECASE)
    text = re.sub(r'(?<![\w"])inf(inity)?\b', "Infinity", text, flags=re.IGNORECASE)
    try:
        value = json.loads(text, object_pairs_hook=once)
    except json.JSONDecodeError as error:
        raise Invalid(f"{name}: not readable as JSON, {error}") from None
    problems = list(not_finite(value, name))
    if problems:
        raise Invalid(problems)
    return value


def not_finite(value, path):
    if isinstance(value, (dict, list)):
        for key, item in value.items() if isinstance(value, dict) else enumerate(value):
            yield from not_finite(item, f"{path}/{key}")
    elif isinstance(value, float) and not math.isfinite(value):
        yield f"{path} is {value}, not a finite number"


def load():
    return parse(FILE.read_text(encoding="utf-8"), FILE.name)


def measure(tool, data, names, options=()):
    """The tool's figures for these runs."""
    figures = {}
    with tempfile.TemporaryDirectory() as folder:
        for name in names:
            out = pathlib.Path(folder) / f"{name}.json"
            command = [str(tool), str(data), *RUNS[name], *options, "--json", str(out)]
            try:
                done = subprocess.run(command, capture_output=True, text=True)
            except OSError as error:
                raise Invalid(f"{tool} doesn't start: {error}") from None
            if done.returncode != 0 or not out.exists():
                raise Invalid(f"{' '.join(command)}\n{done.stdout[-500:]}{done.stderr}")
            figures[name] = parse(out.read_text(encoding="utf-8"), name)
    return figures


def problems_of(value, shape, path, complete):
    """Where a value isn't what its shape says. Something unmeasured (null) is one only if it has to be complete."""
    if shape == "constants":
        if not isinstance(value, dict) or not value:
            yield f"{path} should be an object with the model's constants"
            return
        shape, complete = dict.fromkeys(value, "number"), True

    if isinstance(shape, dict):
        if not isinstance(value, dict):
            yield f"{path} should be an object"
            return
        for key in shape:
            if key not in value:
                yield f"{path}/{key} is missing"
            else:
                yield from problems_of(value[key], shape[key], f"{path}/{key}", complete)
        for key in value:
            if key not in shape:
                yield f"{path}/{key} is unknown"
    elif isinstance(shape, list):
        if not isinstance(value, list):
            yield f"{path} should be a list"
        elif len(value) != len(shape):
            yield f"{path} should have {len(shape)} values, not {len(value)}"
        else:
            for i, (item, kind) in enumerate(zip(value, shape)):
                yield from problems_of(item, kind, f"{path}/{i}", complete)
    elif value is None:
        if complete:
            yield f"{path} wasn't measured"
    elif isinstance(value, bool) or not isinstance(value, (int, float)):
        yield f"{path} should be a number, not {json.dumps(value)[:40]}"
    elif not math.isfinite(value):
        yield f"{path} is {value}, not a finite number"
    elif shape == "error" and value < 0:
        yield f"{path} is negative ({value}), which this can't be"
    elif shape == "degrees" and abs(value) > 180:
        yield f"{path} is {value}, outside -180 to 180 degrees"


def bass_problems(run, path, complete):
    """Every setting exactly once, in the order everything else relies on, at the sweep's frequencies."""
    if not isinstance(run, dict) or list(run) != ["settings"] or not isinstance(run["settings"], list):
        yield f"{path} should be an object with a list of settings"
        return
    found = []
    for i, setting in enumerate(run["settings"]):
        where = f"{path}/settings/{i}"
        wrong = list(problems_of(setting, BASS_SETTING, where, complete))
        yield from wrong
        if wrong:
            continue
        found.append((setting["attack_position"], setting["release_position"]))
        hz = [point["hz"] for point in setting["by_frequency"]]
        if hz != list(SWEEP_HZ):
            yield f"{where}/by_frequency is at {hz} Hz, not at {list(SWEEP_HZ)}"
    if len(found) < len(run["settings"]):
        return  # which ones are there can't be told

    wrong = False
    for timing in dict.fromkeys([*TIMINGS, *found]):
        name = f"{path}: attack {timing[0]}, release {timing[1]}"
        count = found.count(timing)
        if timing not in TIMINGS:
            yield f"{name} is unknown"
        elif count == 0:
            yield f"{name} is missing"
        elif count > 1:
            yield f"{name} is there {count} times"
        wrong = wrong or timing not in TIMINGS or count != 1
    if not wrong and found != TIMINGS:
        yield f"{path}: the settings are in another order"


def validate(figures, names, complete=False):
    """Raises Invalid unless the figures are these runs, whole and finite. complete: nothing unmeasured either."""
    if not isinstance(figures, dict):
        raise Invalid("the figures should be an object")
    problems = [f"{name} is missing" for name in names if name not in figures]
    problems += [f"{name} is unknown" for name in figures if name not in names]
    for name in names:
        if name == "bass_training" and name in figures:
            problems += bass_problems(figures[name], name, complete)
        elif name in figures:
            problems += problems_of(figures[name], EVALUATION, name, complete)
    if not problems and {"training", "test"} <= set(names) \
            and figures["training"]["constants"] != figures["test"]["constants"]:
        problems.append("training and test have different constants: two models were measured")
    if problems:
        raise Invalid(problems)


def validate_baseline(baseline):
    try:
        validate(baseline["figures"], RUNS, complete=True)
        judging, tolerance = baseline["judging"], baseline["numerical_tolerance"]
        problems = [*problems_of(judging["margins"], MARGINS, "margins", True),
                    *problems_of(judging["slowest_release_seconds"], ["error"] * 2, "slowest_release_seconds", True),
                    *(p for key in ("other_figures", "phase_degrees")
                      for p in problems_of(tolerance[key], "error", f"numerical_tolerance/{key}", True))]
        if problems:
            raise Invalid(problems)
    except KeyError as error:
        raise Invalid(f"baseline: {error.args[0]} is missing") from None
    except Invalid as error:
        raise Invalid([f"baseline: {line}" for line in str(error).splitlines()]) from None


def degrees_apart(a, b):
    """Between two angles the short way round: 179 and -179 are 2 apart."""
    return abs((a - b + 180.0) % 360.0 - 180.0)


def differences(old, new, path=""):
    """(path, old, new, difference) of every number; None where one of them is missing."""
    if isinstance(old, dict) and isinstance(new, dict):
        for key in {**old, **new}:
            yield from differences(old.get(key), new.get(key), f"{path}/{key}")
    elif isinstance(old, list) and isinstance(new, list) and len(old) == len(new):
        for i, (a, b) in enumerate(zip(old, new)):
            yield from differences(a, b, f"{path}/{i}")
    elif isinstance(old, (int, float)) and isinstance(new, (int, float)):
        yield path, old, new, degrees_apart(old, new) if "phase" in path else abs(old - new)
    elif old != new:
        yield path, old, new, None


def apart(baseline, old, new):
    """The differences above the numerical tolerance. Both have to be validated: a NaN is above nothing."""
    limits = baseline["numerical_tolerance"]
    for path, a, b, gap in differences(old, new):
        if gap is None or gap > (limits["phase_degrees"] if "phase" in path else limits["other_figures"]):
            yield path, a, b


def check(baseline, figures):
    validate_baseline(baseline)
    validate(figures, RUNS)
    wrong = list(apart(baseline, baseline["figures"], figures))
    for path, old, new in wrong:
        print(f"differs: {path}: {old} in the baseline, {new} now")
    print(f"{sum(1 for _ in differences(baseline['figures'], figures))} figures, {len(wrong)} differ")
    return len(wrong)


def check_comparable(baseline, figures):
    """The hardware's own figures don't depend on the candidate. If they moved, the recordings or the analysis did."""
    problems = []
    old, new = ([{"positions": [s["attack_position"], s["release_position"]],
                  "h2_h3_percent": s["h2_h3_percent"]["hardware"],
                  "by_frequency": [point["hardware"] for point in s["by_frequency"]]}
                 for s in f["bass_training"]["settings"]] for f in (baseline["figures"], figures))
    moved = list(apart(baseline, old, new))
    if moved:
        path, a, b = moved[0]
        problems.append(f"{len(moved)} of the hardware's figures differ from the baseline's "
                        f"({path}: {a} there, {b} here): these are other recordings or another analysis")
    for name in ("training", "test"):
        if name in figures:
            before, now = (set(f[name]["constants"]) for f in (baseline["figures"], figures))
            problems += [f"{name}/constants/{key} is {'missing' if key in before else 'unknown'}"
                         for key in sorted(before ^ now)]
    if problems:
        raise Invalid(problems)


def judged(figures):
    """(group, name, error) of everything a candidate is judged by. All are errors: lower is better."""
    for name in ("training", "test"):
        if name not in figures:
            continue
        run = figures[name]
        yield "envelope_total_db", f"{name}: gain reduction over time, all", run["envelope_rms_db"]
        for kind, labels in (("timing", [f"attack {a}, release {r}" for a, r in TIMINGS]),
                             ("threshold", THRESHOLDS), ("ratio", RATIOS)):
            for label, value in zip(labels, run[f"envelope_rms_db_by_{kind}"]):
                yield "envelope_part_db", f"{name}: {kind} {label}", value
        yield "onsets_db", f"{name}: first 30 ms after onsets", run["onsets_db"]
        if name == "training":
            yield "steady_tones_db", "compression curve, steady tones", run["steady_tones_db"]
    for (attack, release), s in zip(TIMINGS, figures["bass_training"]["settings"]):
        where = f"bass, attack {attack}, release {release}"
        sizes = s["h2_h3_percent"]
        for h in (0, 1):
            model, hardware = sizes["model"][h], sizes["hardware"][h]
            yield "harmonic_percent", f"{where}: H{h + 2} size", None if model is None else abs(model - hardware)
            yield "harmonic_percent", f"{where}: H{h + 2} size and phase", s["h2_h3_miss_percent"][h]
        yield "onsets_db", f"{where}: onsets", s["onsets_db"]
        yield "recovery_db", f"{where}: recovery", s["recovery_rms_db"]


def without_part(name):
    """A target's name: the same for the training and the test recordings."""
    return re.sub("^(training|test): ", "", name)


def parts_of(baseline):
    """For each possible target, the names of its measurements."""
    parts = collections.defaultdict(set)
    for _, name, _ in judged(baseline["figures"]):
        parts[without_part(name)].add(name)
    return parts


def unconfirmable(baseline, targets):
    """The targets that the test recordings say nothing about."""
    parts = parts_of(baseline)
    return [target for target in targets if f"test: {target}" not in parts[target]]


def judge(baseline, figures, targets=()):
    """The outcome of a comparison, and whether it meets the whole rule for accepting a candidate."""
    validate_baseline(baseline)
    final = "test" in figures
    validate(figures, RUNS if final else TRAINING)
    check_comparable(baseline, figures)
    for target in targets:
        if target not in parts_of(baseline):
            raise ValueError(f"no measurement is called {target!r}")

    margins = baseline["judging"]["margins"]
    before = {name: value for _, name, value in judged(baseline["figures"])}
    measurements = []
    for group, name, now in judged(figures):
        if now is None:
            verdict = "missing"
        elif abs(now - before[name]) <= margins[group]:
            verdict = "same"
        else:
            verdict = "better" if now < before[name] else "worse"
        measurements.append(Measurement(name, before[name], now, verdict))

    wanted = [m.verdict for m in measurements if without_part(m.name) in targets] if targets \
        else ["better"] if any(m.verdict == "better" for m in measurements) else ["same"]

    low, high = baseline["judging"]["slowest_release_seconds"]
    shipped, release = (f["training"]["slowest_release_seconds"] for f in (baseline["figures"], figures))
    verdict = "missing" if release is None else "same" if low <= release <= high else "worse"
    measurements.append(Measurement("slowest release", shipped, release, verdict))

    verdicts = {m.verdict for m in measurements}
    if "missing" in verdicts:
        outcome = "INCOMPLETE"
    elif "worse" in verdicts:
        outcome = "REGRESSED"
    else:
        outcome = "IMPROVED" if all(v == "better" for v in wanted) else "UNCHANGED"

    notes = []
    if not targets:
        notes.append("No target was named, so this only says whether anything got better.")
    notes += [f"The test recordings say nothing about {t!r}: an improvement there can't be confirmed with them."
              for t in unconfirmable(baseline, targets)]
    if not final:
        notes.append("Training recordings only.")
    return Judgement(outcome, outcome == "IMPROVED" and not notes, measurements, notes)


def report(baseline, judgement):
    """Prints a judgement and gives its exit code."""
    low, high = baseline["judging"]["slowest_release_seconds"]
    for m in judgement.measurements:
        if m.verdict == "missing":
            print(f"  missing {m.name}: the tool can't work it out for this candidate")
        elif m.verdict != "same":
            limits = f"  (limits {low} to {high} s)" if m.name == "slowest release" else ""
            print(f"  {m.verdict:7} {m.name:52} {m.before:7.3f} -> {m.now:7.3f}{limits}")
    counts = collections.Counter(m.verdict for m in judgement.measurements)
    print(", ".join(f"{counts[v]} {v}" for v in ("better", "worse", "same", "missing")))
    for line in baseline["judging"]["not_covered"]:
        print(f"Not covered: {line}")
    for note in judgement.notes:
        print(f"Note: {note}")
    standing = ""
    if judgement.outcome == "IMPROVED":
        standing = ", confirmed on the test recordings" if judgement.confirmed else \
            ", PROVISIONAL: this doesn't accept the candidate"
    print(f"{judgement.outcome}{standing}")
    return 0 if judgement.confirmed else EXIT[judgement.outcome]


def compare(baseline, args, options):
    """Measures and judges a candidate. The test recordings are used only where they can decide something."""
    figures = measure(args.tool, args.data, TRAINING, options)
    judgement = judge(baseline, figures, args.target)
    if args.final:
        if judgement.outcome == "IMPROVED" and not unconfirmable(baseline, args.target):
            figures.update(measure(args.tool, args.data, ["test"], options))
            judgement = judge(baseline, figures, args.target)
        else:
            print("The test recordings weren't used: they couldn't accept this candidate.")
    return report(baseline, judgement)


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


def main(arguments):
    options = []
    if "--" in arguments:
        at = arguments.index("--")
        arguments, options = arguments[:at], arguments[at + 1:]

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("check", "compare", "write"))
    parser.add_argument("reference", nargs="*", help="write: version and commit")
    parser.add_argument("--data", type=pathlib.Path, default=ROOT / "data/converted")
    parser.add_argument("--tool", type=pathlib.Path, default=ROOT / "build/eburklangopto-fit")
    parser.add_argument("--target", action="append", default=[], metavar="NAME")
    parser.add_argument("--final", action="store_true")
    args = parser.parse_args(arguments)

    if (options or args.target or args.final) and args.command != "compare":
        parser.error("--target, --final and options for the fitting tool go with compare only")
    if args.final and not args.target:
        parser.error("--final needs a --target: what the candidate is meant to improve")
    if len(args.reference) != (2 if args.command == "write" else 0):
        parser.error("write needs a version and a commit; the others take neither")

    try:
        baseline = load()
        if args.command != "write":
            validate_baseline(baseline)
        if args.command == "compare":
            known = parts_of(baseline)
            for target in args.target:
                if target not in known:
                    parser.error(f"no measurement is called {target!r}. There are:\n  " + "\n  ".join(known))
            return compare(baseline, args, options)

        figures = measure(args.tool, args.data, RUNS)
        if args.command == "check":
            return 1 if check(baseline, figures) else 0

        validate(figures, RUNS, complete=True)
    except Invalid as error:
        print(f"{error}\nINVALID")
        return EXIT["INVALID"]

    baseline["reference"]["version"], baseline["reference"]["commit"] = args.reference
    baseline["figures"] = rounded(figures)
    FILE.write_text(text(baseline) + "\n", encoding="utf-8")
    print(f"{FILE} written")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
