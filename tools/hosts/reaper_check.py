# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only
"""Checks the plugin inside REAPER on macOS: python -I reaper_check.py <folder with the .vst3 and .clap> <work folder> [out.json]

REAPER runs with a configuration of its own in the work folder, so the user's settings and plugins stay out of it.
Offline renders only: nothing is played. Needs NumPy.
"""
import json, os, pathlib, subprocess, sys, time
import numpy as np

REAPER = "/Applications/REAPER.app/Contents/MacOS/REAPER"
SECONDS = 3.0
PROJECTS = {"8x": 1, "off": 0}  # every control moved, and another oversampling than the default 4x
OFFSETS = [0, 1, 100, 385, 511, 777, 1023]  # samples after one second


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


def first_difference(a, b, threshold=1e-4):
    n = min(a.shape[1], b.shape[1])
    where = np.flatnonzero(np.abs(a[:, :n] - b[:, :n]).max(axis=0) > threshold)
    return int(where[0]) if len(where) else None


def peak_db(x):
    return round(20 * np.log10(max(float(np.abs(x).max()), 1e-12)), 1)


def main():
    plugins, work = (pathlib.Path(a).resolve() for a in sys.argv[1:3])
    work.mkdir(parents=True, exist_ok=True)
    # Tolerance 0: every new plugin draws two units at random, and only without their spread do two plugins agree.
    settings = "Threshold=0.35,Gain=0.2,Tolerance=0"
    jobs = []

    for rate in (44100, 48000, 96000, 192000):
        write_wav(work / f"in{rate}.wav", music(rate), rate)
    def job(name, fmt, rate=48000, instances=1, values=settings, moves="", bypass=0, again=0):
        jobs.append(f"{name}|{fmt}|{rate}|{work}/in{rate}.wav|{instances}|{values}|{moves}|{bypass}|{int(again)}")

    for fmt in ("VST3", "CLAP"):
        for rate in (44100, 48000, 96000, 192000):
            job(f"{fmt}-{rate}", fmt, rate, again=rate == 48000)
            job(f"{fmt}-{rate}-neutral", fmt, rate, values="Mix=0,Tolerance=0")
        job(f"{fmt}-bypass", fmt, bypass=1)
        job(f"{fmt}-sixteen", fmt, instances=16)
        for name, oversampling in PROJECTS.items():
            job(f"{fmt}-{name}", fmt, again=1, values="Input Drive=0.6,Threshold=0.3,Ratio=0.6,Attack=0.3,Release=0.4,"
                f"Timing=0.667,Gain=0.3,Mix=0.9,Stereo Mode=0.333,Tolerance=0,Output Trim=0.4,Oversampling={oversampling}")
        for offset in OFFSETS:
            job(f"{fmt}-step{offset}", fmt, moves=f"Gain@{(48000 + offset) / 48000:.9f}=0.8")

    (work / "jobs.txt").write_text("\n".join(jobs) + "\n")
    (work / "empty.rpp").write_text('<REAPER_PROJECT 0.1 "7.0" 0\n>\n')
    (work / "log.txt").unlink(missing_ok=True)
    config = work / "config"
    config.mkdir(exist_ok=True)
    (config / "reaper.ini").write_text(
        f"[REAPER]\nvstpath_arm64={plugins}\nvstpath64={plugins}\nclap_path_macos-aarch64={plugins}\n"
        "verchk=0\nloadlastproj=0\n"
        # Without these a first start stops to ask for an audio device, and adds the usual plugin folders.
        "coreaudiobs=512\ncoreaudiobsuse=1\ncoreaudiosrate=48000\ncoreaudiosrateuse=1\n"
        "coreaudioindevnew=<none>\ncoreaudiooutdevnew=<none>\nvstfullstate=33605\n")
    run = subprocess.Popen([REAPER, "-cfgfile", str(config / "reaper.ini"), "-newinst", "-nosplash", "-noactivate",
                            str(pathlib.Path(__file__).resolve().parent / "reaper_render.lua")],
                           env={**os.environ, "OPTO_CHECK": str(work), "CLAP_PATH": str(plugins)},
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    log = work / "log.txt"
    end = time.time() + 60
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
        r["delay left after the host's compensation, samples"] = {}
        for rate in (44100, 48000, 96000, 192000):
            source, neutral = read_wav(work / f"in{rate}.wav"), out[f"{fmt}-{rate}-neutral"]
            a, b = source[0, rate // 2:rate], neutral[0]
            lags = range(-130, 131)
            r["delay left after the host's compensation, samples"][rate] = int(
                lags[int(np.argmax([np.dot(a, b[rate // 2 + k:rate + k]) for k in lags]))])
        r["bypassed against the input, dB"] = peak_db(out[f"{fmt}-bypass"] - read_wav(work / "in48000.wav"))
        r["sixteen tracks against sixteen times one, dB"] = peak_db(out[f"{fmt}-sixteen"] / 16 - out[f"{fmt}-48000"])
        r["gain step: first change, samples after its point"] = {
            o: (lambda d: None if d is None else d - 48000 - o)(
                first_difference(out[f"{fmt}-step{o}"], out[f"{fmt}-48000"])) for o in OFFSETS}
    report["VST3 against CLAP, dB"] = {str(rate): peak_db(out[f"VST3-{rate}"] - out[f"CLAP-{rate}"])
                                       for rate in (44100, 48000, 96000, 192000)}
    # The first render comes right after another oversampling was chosen: a CLAP is running by then and may render at
    # 4x, the factor whose latency REAPER knows. The reopened project must have its own in both formats, from the
    # first sample to the last.
    report["reopened project, every control moved, other oversampling: VST3 against CLAP"] = {
        name: {"largest difference, dB": peak_db(again[f"VST3-{name}"] - again[f"CLAP-{name}"]),
               "first differing sample": first_difference(again[f"VST3-{name}"], again[f"CLAP-{name}"])}
        for name in PROJECTS}
    print(json.dumps(report, indent=1))
    if len(sys.argv) > 3:
        pathlib.Path(sys.argv[3]).write_text(json.dumps(report, indent=1) + "\n")


main()
