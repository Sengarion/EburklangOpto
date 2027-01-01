# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only
"""Checks the plugin inside REAPER on macOS: python -I reaper_check.py <folder with the .vst3 and .clap> <work folder> [out.json]

The exit code is 1 if a check under "failed" in the report didn't pass.

REAPER runs with a configuration of its own in the work folder, so the user's settings and plugins stay out of it.
Offline renders only: nothing is played. Needs NumPy.
"""
import json, os, pathlib, subprocess, sys, time
import numpy as np

REAPER = "/Applications/REAPER.app/Contents/MacOS/REAPER"
SECONDS = 3.0
RATES = (44100, 48000, 96000, 192000)
PROJECTS = {"8x": 1, "off": 0}  # every control moved, and another oversampling than the default 4x
SETTLE = 1.0    # seconds from the last change to a "settled" export
SAME = -140.0   # dB: below 24 bits, so the same file
OFFSETS = [0, 1, 100, 385, 511, 777, 1023]  # samples after one second
BLOCK = 512     # samples REAPER renders at a time, as set below
RINGING = 61    # samples: the delay of the 4x filters. Linear in phase, they ring as long before a change as after it
JITTER = 4      # samples: the signal's own slope moves the first visible change a little


def write_wav(path, audio, rate):
    data = audio.astype("<f4").T.tobytes()
    head = b"WAVEfmt " + np.array([16], "<u4").tobytes() + np.array([3, 2], "<u2").tobytes()
    head += np.array([rate, rate * 8], "<u4").tobytes() + np.array([8, 32], "<u2").tobytes()
    head += b"data" + np.array([len(data)], "<u4").tobytes()
    path.write_bytes(b"RIFF" + np.array([len(head) + len(data)], "<u4").tobytes() + head + data)


def read_wav(path):
    raw = path.read_bytes()
    at = 12
    while at < len(raw):
        name, size = raw[at:at + 4], int.from_bytes(raw[at + 4:at + 8], "little")
        if name == b"data":
            return np.frombuffer(raw[at + 8:at + 8 + size], "<f4").reshape(-1, 2).T.astype(float)
        at += 8 + size + size % 2
    raise ValueError(path)


def music(rate):
    """Two different channels with quiet and loud stretches; loud and steady around one second. A little noise, so that
    a delay can't hide behind a period."""
    t = np.arange(int(SECONDS * rate)) / rate
    level = np.where((t > 0.3) & (t < 2.0), 0.4, 0.04)
    noise = 0.02 * np.random.default_rng(1).standard_normal((2, len(t)))
    return np.array([level * np.cos(2 * np.pi * 1300 * t), 0.5 * level * np.cos(2 * np.pi * 380 * t + 1)]) + noise


def first_difference(a, b, start, threshold=1e-4):
    """The first sample from `start` on at which two renders differ."""
    n = min(a.shape[1], b.shape[1])
    where = np.flatnonzero(np.abs(a[:, start:n] - b[:, start:n]).max(axis=0) > threshold)
    return start + int(where[0]) if len(where) else None


def delay(source, rendered, rate):
    """Samples by which the render lags its source, from half a second in."""
    lags = range(-130, 131)
    return int(lags[int(np.argmax([np.dot(source[rate // 2:rate], rendered[rate // 2 + k:rate + k]) for k in lags]))])


def peak_db(x):
    return round(20 * np.log10(max(float(np.abs(x).max()), 1e-12)), 1)


def main():
    plugins, work = (pathlib.Path(a).resolve() for a in sys.argv[1:3])
    work.mkdir(parents=True, exist_ok=True)
    # Tolerance 0: every new plugin draws two units at random, and only without their spread do two plugins agree.
    settings = "Threshold=0.35,Gain=0.2,Tolerance=0"
    jobs = []

    for rate in RATES:
        write_wav(work / f"in{rate}.wav", music(rate), rate)
    def job(name, fmt, rate=48000, instances=1, values=settings, moves="", bypass=0, again=0, wait=0, device=1):
        jobs.append(f"{name}|{fmt}|{rate}|{work}/in{rate}.wav|{instances}|{values}|{moves}|{bypass}|{int(again)}|{wait}|{device}")

    for fmt in ("VST3", "CLAP"):
        for rate in RATES:
            job(f"{fmt}-{rate}", fmt, rate, again=rate == 48000)
            job(f"{fmt}-{rate}-neutral", fmt, rate, values="Mix=0,Tolerance=0")
        job(f"{fmt}-bypass", fmt, bypass=1)
        job(f"{fmt}-sixteen", fmt, instances=16)
        moved = ("Input Drive=0.6,Threshold=0.3,Ratio=0.6,Attack=0.3,Release=0.4,"
                 "Timing=0.667,Gain=0.3,Mix=0.9,Stereo Mode=0.333,Tolerance=0,Output Trim=0.4")
        job(f"{fmt}-4x", fmt, values=moved)  # the same at the default oversampling
        # As a user has it: two drawn units at full Tolerance, which the project must bring back.
        job(f"{fmt}-recall", fmt, again=1, values=moved.replace("Tolerance=0", "Tolerance=1"))
        for name, oversampling in PROJECTS.items():
            values = f"{moved},Oversampling={oversampling}"
            job(f"{fmt}-{name}", fmt, again=1, values=values)
            job(f"{fmt}-{name}-settled", fmt, values=values, wait=SETTLE)
            for rate in RATES:
                job(f"{fmt}-{rate}-neutral-{name}", fmt, rate, values=f"Mix=0,Tolerance=0,Oversampling={oversampling}",
                    wait=SETTLE)
        for offset in OFFSETS:
            job(f"{fmt}-step{offset}", fmt, moves=f"Gain@{(48000 + offset) / 48000:.9f}=0.8")

        job(f"{fmt}-closed", fmt, again=1, device=0)  # the plugin's first block ever is the file's first

    # REAPER may not open its audio device again after a project at 192 kHz, or once it was closed: those come last.
    jobs.sort(key=lambda j: (j.split("|")[10] == "0", j.split("|")[2] == "192000"))
    (work / "jobs.txt").write_text("\n".join(jobs) + "\n")
    (work / "empty.rpp").write_text('<REAPER_PROJECT 0.1 "7.0" 0\n>\n')
    (work / "log.txt").unlink(missing_ok=True)
    config = work / "config"
    config.mkdir(exist_ok=True)
    (config / "reaper.ini").write_text(
        f"[REAPER]\nvstpath_arm64={plugins}\nvstpath64={plugins}\nclap_path_macos-aarch64={plugins}\n"
        "verchk=0\nloadlastproj=0\n"
        # Without these a first start stops to ask for an audio device, and adds the usual plugin folders.
        f"coreaudiobs={BLOCK}\n" "coreaudiobsuse=1\ncoreaudiosrate=48000\ncoreaudiosrateuse=1\n"
        "coreaudioindevnew=<none>\ncoreaudiooutdevnew=<none>\nvstfullstate=33605\n")
    run = subprocess.Popen([REAPER, "-cfgfile", str(config / "reaper.ini"), "-newinst", "-nosplash", "-noactivate",
                            str(pathlib.Path(__file__).resolve().parent / "reaper_render.lua")],
                           env={**os.environ, "OPTO_CHECK": str(work), "CLAP_PATH": str(plugins)},
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    log = work / "log.txt"
    end = time.time() + 120
    while time.time() < end and run.poll() is None and not (log.exists() and "\nend " in "\n" + log.read_text()):
        time.sleep(0.5)
    opened = subprocess.run(["lsof", "-p", str(run.pid), "-Fn"], capture_output=True, text=True).stdout
    run.kill()  # only the instance started here; it has nothing to save
    text = log.read_text() if log.exists() else "REAPER never ran the script"
    if "FAILED" in text or "end " not in text:
        sys.exit(text)
    # REAPER names a VST3's file, but only the ID of a CLAP; the last project still has that one open.
    files = {line.split(" ", 2)[2] for line in text.splitlines() if line.startswith("file VST3")}
    files |= {line[1:] for line in opened.splitlines() if "Eburklang Opto.clap/Contents/MacOS" in line}
    if len(files) != 2 or not all(file.startswith(str(plugins)) for file in files):
        sys.exit(f"REAPER loaded another copy of the plugin: {files}")

    out = {name.split("|")[0]: read_wav(work / f"{name.split('|')[0]}.wav") for name in jobs}
    again = {name: read_wav(work / f"{name}-again.wav") for name in out if (work / f"{name}-again.wav").exists()}
    report = {"host": "REAPER " + text.split("end ")[1].strip()}

    for fmt in ("VST3", "CLAP"):
        r = report[fmt] = {}
        r["project saved, reopened, rendered again: largest difference, dB"] = {
            n: peak_db(out[n] - again[n]) for n in again if n.startswith(fmt)}
        r["drawn units against Tolerance 0, dB"] = peak_db(out[f"{fmt}-recall"] - out[f"{fmt}-4x"])
        r["audio device closed against running, dB"] = peak_db(out[f"{fmt}-closed"] - out[f"{fmt}-48000"])
        r["delay left after the host's compensation, samples"] = {
            f"{rate}{name}": delay(read_wav(work / f"in{rate}.wav")[0], out[f"{fmt}-{rate}-neutral{name}"][0], rate)
            for rate in RATES for name in ["", *(f"-{p}" for p in PROJECTS)]}
        r["bypassed against the input, dB"] = peak_db(out[f"{fmt}-bypass"] - read_wav(work / "in48000.wav"))
        r["sixteen tracks against sixteen times one, dB"] = peak_db(out[f"{fmt}-sixteen"] / 16 - out[f"{fmt}-48000"])
        r["gain step: first change, samples after its point"] = {
            o: (lambda d: None if d is None else d - 48000 - o)(
                first_difference(out[f"{fmt}-step{o}"], out[f"{fmt}-48000"], 40000)) for o in OFFSETS}
    report["VST3 against CLAP, dB"] = {str(rate): peak_db(out[f"VST3-{rate}"] - out[f"CLAP-{rate}"])
                                       for rate in RATES}
    # Another oversampling was chosen. Exported in the same instant, as only a script can, a CLAP may still render at 4x,
    # the factor whose latency REAPER knows; either will do, but not a mixture. Exported after a moment, or from the reopened project,
    # the file must have the chosen factor in both formats, from the first sample to the last.
    report["another oversampling chosen, every control moved: largest difference, dB"] = exports = {}
    for name in PROJECTS:
        for fmt in ("VST3", "CLAP"):
            exports[f"{fmt}-{name}"] = {
                "exported at once against 4x": peak_db(out[f"{fmt}-{name}"] - out[f"{fmt}-4x"]),
                "exported at once against reopened": peak_db(out[f"{fmt}-{name}"] - again[f"{fmt}-{name}"]),
                "reopened against 4x": peak_db(again[f"{fmt}-{name}"] - out[f"{fmt}-4x"]),
                "settled against reopened": peak_db(out[f"{fmt}-{name}-settled"] - again[f"{fmt}-{name}"]),
                "reopened against the VST3": peak_db(again[f"{fmt}-{name}"] - again[f"VST3-{name}"])}

    report["failed"] = failed = []
    def expect(ok, what):
        if not ok:
            failed.append(what)
    for name, render in {**out, **{f"{name}, reopened": render for name, render in again.items()}}.items():
        expect(np.abs(render).max() > 0, f"{name}: a silent file")  # REAPER alone makes one when its media is offline
    # REAPER passes a script's settings on when it runs the plugin. Without its device that is during the render.
    for line in text.splitlines():
        if line.startswith("device "):
            _, runs, name = line.split(" ", 2)
            expect(runs == ("0" if name.endswith("-closed") else "1"), f"{name}: not tested, REAPER's audio device was "
                   + ("running" if runs == "1" else "closed"))
    for fmt in ("VST3", "CLAP"):
        for where, samples in report[fmt]["delay left after the host's compensation, samples"].items():
            expect(samples == 0, f"{fmt}-{where}: {samples} samples of delay left")
        # An ordinary project, nothing pending: reopened, it must render the same file.
        for name in (f"{fmt}-48000", f"{fmt}-closed", f"{fmt}-recall"):
            difference = report[fmt]["project saved, reopened, rendered again: largest difference, dB"][name]
            expect(difference <= SAME, f"{name}: the reopened project renders another file ({difference} dB)")
        expect(report[fmt]["drawn units against Tolerance 0, dB"] > -60, f"{fmt}-recall: the units make no difference, so "
               "their recall isn't tested")
        # CLAP: the change is at its own sample. VST3: at the start of REAPER's block, or later, but never after its point.
        steps = report[fmt]["gain step: first change, samples after its point"]
        for offset, first in steps.items():
            earliest = -RINGING - ((48000 + offset) % BLOCK if fmt == "VST3" else 0)
            expect(first is not None and earliest <= first <= 0,
                   f"{fmt}: a gain step {offset} samples after one second shows at {first}, not within {earliest} to 0")
        if fmt == "CLAP" and None not in steps.values():
            expect(max(steps.values()) - min(steps.values()) <= JITTER, f"CLAP: gain steps land unevenly: {steps}")
        for what in ("bypassed against the input, dB", "sixteen tracks against sixteen times one, dB",
                     "audio device closed against running, dB"):
            expect(report[fmt][what] <= SAME, f"{fmt}: {what}")
    for rate, difference in report["VST3 against CLAP, dB"].items():
        expect(difference <= SAME, f"VST3 against CLAP at {rate}")
    for name, e in exports.items():
        expect(min(e["exported at once against 4x"], e["exported at once against reopened"]) <= SAME,
               f"{name}: exported at once, the file has neither the former nor the chosen oversampling throughout")
        expect(e["reopened against 4x"] > -60, f"{name}: the chosen oversampling makes no difference, so nothing is tested")
        for what in ("settled against reopened", "reopened against the VST3"):
            expect(e[what] <= SAME, f"{name}: {what}")
    print(json.dumps(report, indent=1))
    if len(sys.argv) > 3:
        pathlib.Path(sys.argv[3]).write_text(json.dumps(report, indent=1) + "\n")
    sys.exit(1 if failed else 0)


main()
