#!/usr/bin/env python3
"""Guided vocal test: sing with earphones into Voice2Midi -> Surge XT and get a report.

    tools/vocal_test.py                      # interactive session (~3 min), put earphones on
    tools/vocal_test.py --voice high         # skip the voice-range question
    tools/vocal_test.py --simulate           # synthetic singer instead of the mic (self-test)
    tools/vocal_test.py --analyze DIR        # re-analyse a previous session

Each exercise plays a reference tone in your earphones, counts down, and records you
singing while Surge XT plays what Voice2Midi sends. Everything is saved to
build/vocal-test/<timestamp>/ (input.wav, midi.csv, synth.wav, report.md).
"""
import argparse
import csv
import datetime
import json
import math
import os
import random
import shutil
import signal
import statistics
import struct
import subprocess
import sys
import time
import wave

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
SURGE_DIR = os.environ.get("SURGE_DIR", os.path.expanduser("~/.local/opt/surge-xt"))
SURGE_CLI = os.path.join(SURGE_DIR, "usr/bin/surge-xt-cli")
SR = 48000

TTY = sys.stdout.isatty()
def col(code, s): return f"\033[{code}m{s}\033[0m" if TTY else s
B = lambda s: col("1", s)
DIM = lambda s: col("2", s)
GREEN = lambda s: col("32", s)
RED = lambda s: col("31", s)
YEL = lambda s: col("33", s)
CYAN = lambda s: col("36", s)

NOTE_NAMES = ["C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"]
def nn(m): return f"{NOTE_NAMES[int(m) % 12]}{int(m) // 12 - 1}"


# --------------------------------------------------------------------------- exercises
# ref: reference notes as offsets from the base note (played before singing).
EXERCISES = [
    dict(id="silence", title="Background noise", dur=4.0, ref=[],
         text="Stay QUIET. Don't sing. Measuring the room / mic noise."),
    dict(id="sustain", title="Long steady note", dur=5.0, ref=[7],
         text="Sing the note you hear ('oo') and HOLD it steadily until STOP."),
    dict(id="staccato", title="5 short notes", dur=6.0, ref=[7],
         text="Sing 5 SHORT separate notes on that pitch:  la . la . la . la . la"),
    dict(id="scale", title="Legato scale", dur=7.0, ref=[0, 2, 4, 5, 7],
         text="Sing the 5 notes you heard SMOOTHLY in one breath:  do re mi fa sol"),
    dict(id="vibrato", title="Vibrato", dur=6.0, ref=[7],
         text="Hold the note WITH VIBRATO (wavy pitch), like a classical singer."),
    dict(id="crescendo", title="Crescendo", dur=6.0, ref=[7],
         text="Hold the note: start VERY SOFT and grow gradually to LOUD."),
    dict(id="dynamics", title="Soft / medium / loud", dur=6.0, ref=[7],
         text="Sing 3 separate notes:  soft ...  medium ...  LOUD"),
    dict(id="slide", title="Slide", dur=5.0, ref=[0, 7],
         text="Start on the LOW note, then SLIDE smoothly up to the HIGH note and hold it."),
]


# --------------------------------------------------------------------------- audio helpers
def write_wav(path, samples, sr=SR):
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(sr)
        w.writeframes(b"".join(struct.pack("<h", max(-32767, min(32767, int(x * 32767)))) for x in samples))


def tone(midi, dur, amp=0.25, sr=SR):
    f = 440.0 * 2 ** ((midi - 69) / 12)
    n = int(dur * sr)
    out = []
    for i in range(n):
        t = i / sr
        env = min(1.0, t / 0.02, (dur - t) / 0.08)
        out.append(amp * env * (math.sin(2 * math.pi * f * t) + 0.3 * math.sin(4 * math.pi * f * t)))
    return out


def play(samples, path):
    write_wav(path, samples)
    for player in (["pw-play", path], ["aplay", "-q", path]):
        if shutil.which(player[0]):
            subprocess.run(player, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            return


# --------------------------------------------------------------------------- simulated singer
def simulate_session(base, path):
    """Render a whole session as a 'singer' would perform it. Returns windows [(start, end)] in samples."""
    rnd = random.Random(7)
    T = base + 7
    events = []  # (t0, t1, curve(t)->(midi, db))

    def note(t0, dur, midi, db, cents=0.0, vib=0.0):
        def c(t, t0=t0, dur=dur):
            u = t - t0
            env = min(1.0, u / 0.03, (dur - u) / 0.05)
            m = midi + cents / 100 + (vib * math.sin(2 * math.pi * 5.5 * u) * min(1, u / 0.5) if vib else 0)
            return m, db + 20 * math.log10(max(env, 1e-4))
        events.append((t0, t0 + dur, c))

    windows = []
    t = 1.0
    for ex in EXERCISES:
        t += 2.0  # instructions + reference tone
        w0 = t
        s = w0 + 0.4
        if ex["id"] == "sustain":
            note(s, 4.0, T, -14, cents=12)
        elif ex["id"] == "staccato":
            for i in range(5):
                note(s + i * 1.0, 0.45, T, -14, cents=rnd.uniform(-15, 15))
        elif ex["id"] == "scale":
            steps = [0, 2, 4, 5, 7]
            def c(tt, s=s):
                u = tt - s
                k = min(4, int(u / 1.0))
                frac = u - k * 1.0
                m = base + steps[k]
                if k < 4 and frac > 0.94:  # 60 ms glide into the next note
                    m += (steps[k + 1] - steps[k]) * (frac - 0.94) / 0.06
                env = min(1.0, u / 0.03, (5.0 - u) / 0.05)
                return m, -14 + 20 * math.log10(max(env, 1e-4))
            events.append((s, s + 5.0, c))
        elif ex["id"] == "vibrato":
            note(s, 4.6, T, -14, vib=0.4)
        elif ex["id"] == "crescendo":
            def c(tt, s=s):
                u = tt - s
                env = min(1.0, u / 0.03, (5.0 - u) / 0.05)
                return T, -42 + 34 * (u / 5.0) + 20 * math.log10(max(env, 1e-4))
            events.append((s, s + 5.0, c))
        elif ex["id"] == "dynamics":
            for i, db in enumerate((-32, -20, -8)):
                note(s + i * 1.8, 1.2, T, db)
        elif ex["id"] == "slide":
            def c(tt, s=s):
                u = tt - s
                m = base if u < 0.6 else (T if u > 2.1 else base + 7 * (u - 0.6) / 1.5)
                env = min(1.0, u / 0.03, (3.6 - u) / 0.05)
                return m, -14 + 20 * math.log10(max(env, 1e-4))
            events.append((s, s + 3.6, c))
        t = w0 + ex["dur"]
        windows.append((int(w0 * SR), int(t * SR)))
    total = t + 1.5

    n = int(total * SR)
    x = [rnd.gauss(0, 0.0004) for _ in range(n)]  # mic hiss ~ -68 dBFS
    for (t0, t1, curve) in events:
        phase = 0.0
        for i in range(int(t0 * SR), min(n, int(t1 * SR))):
            midi, db = curve(i / SR)
            f = 440.0 * 2 ** ((midi - 69) / 12)
            phase += 2 * math.pi * f / SR
            a = 10 ** (db / 20)
            # voice-like spectrum: falling harmonics + a little breath
            v = (math.sin(phase) + 0.5 * math.sin(2 * phase) + 0.35 * math.sin(3 * phase)
                 + 0.2 * math.sin(4 * phase) + 0.1 * math.sin(5 * phase))
            x[i] += a * 0.55 * v + a * 0.02 * rnd.gauss(0, 1)
    write_wav(path, x)
    return windows


# --------------------------------------------------------------------------- process control
class Procs:
    def __init__(self):
        self.items = []

    def start(self, args, log):
        p = subprocess.Popen(args, stdout=open(log, "w"), stderr=subprocess.STDOUT, start_new_session=True)
        self.items.append(p)
        return p

    def stop_all(self):
        for p in reversed(self.items):
            if p.poll() is None:
                try:
                    os.killpg(p.pid, signal.SIGINT)
                    p.wait(timeout=5)
                except Exception:
                    try:
                        os.killpg(p.pid, signal.SIGKILL)
                    except Exception:
                        pass


def wait_for(pred, timeout, step=0.1):
    end = time.time() + timeout
    while time.time() < end:
        if pred():
            return True
        time.sleep(step)
    return False


def build():
    if not os.path.exists(os.path.join(BUILD, "CMakeCache.txt")):
        subprocess.run(["cmake", "-S", ROOT, "-B", BUILD, "-DCMAKE_BUILD_TYPE=Release"], check=True, stdout=subprocess.DEVNULL)
    r = subprocess.run(["cmake", "--build", BUILD, "-j", str(os.cpu_count() or 4), "--target", "v2m_live", "wav2mid"],
                       capture_output=True, text=True)
    if r.returncode:
        print(r.stdout[-2000:], r.stderr[-2000:])
        sys.exit("build failed")


def find_patch(name):
    if not name:
        return None
    if os.path.isfile(name):
        return os.path.abspath(name)
    for d in ("patches_factory", "patches_3rdparty"):
        root = os.path.join(SURGE_DIR, "usr/share/surge-xt", d)
        hits = []
        for dp, _, files in os.walk(root):
            hits += [os.path.join(dp, f) for f in files if f.lower().endswith(".fxp") and name.lower() in f.lower()]
        if hits:
            return sorted(hits)[0]
    sys.exit(f"no Surge patch matches '{name}'")


# --------------------------------------------------------------------------- session
def run_session(args, outdir):
    build()
    if not os.access(SURGE_CLI, os.X_OK):
        subprocess.run([os.path.join(ROOT, "tools/install_surge.sh")], check=True)
    patch = find_patch(args.patch)

    base = 48 if args.voice == "low" else 60
    procs = Procs()
    windows = []
    sim_path = None
    if args.simulate:
        print(DIM("rendering simulated singer..."))
        sim_path = os.path.join(outdir, "simulated_singer.wav")
        windows = simulate_session(base, sim_path)

    v2m = [os.path.join(BUILD, "v2m_live"), "--mpe", "--wait-listener", "--start-delay", "1", "--record-dir", outdir]
    if sim_path:
        v2m += ["--wav", sim_path]
    v2m += args.v2m_args
    v2m_proc = procs.start(v2m, os.path.join(outdir, "v2m_live.log"))

    def cleanup(*_):
        procs.stop_all()
        sys.exit(130)
    signal.signal(signal.SIGINT, cleanup)

    try:
        if not wait_for(lambda: "'Voice2Midi'" in subprocess.run(["aconnect", "-i"], capture_output=True, text=True).stdout, 5):
            sys.exit("Voice2Midi MIDI port did not appear (see v2m_live.log)")
        listing = subprocess.run([SURGE_CLI, "-l"], capture_output=True, text=True).stdout
        idx = next((l.split("[")[1].split("]")[0] for l in listing.splitlines() if "MIDI Device" in l and "Voice2Midi out" in l), None)
        if idx is None:
            sys.exit("Surge cannot see the Voice2Midi port")
        surge = [SURGE_CLI, f"--midi-input={idx}", "--audio-interface=0.0", "--sample-rate=48000", "--buffer-size=256", "--no-stdin"]
        if patch:
            surge.append(f"--init-patch={patch}")
        surge_log = os.path.join(outdir, "surge.log")
        procs.start(surge, surge_log)
        if not wait_for(lambda: "Opened MIDI Input" in open(surge_log).read(), 15):
            sys.exit("Surge did not open the Voice2Midi port (see surge.log)")

        # Record what the synth plays (earphone feed) for the report.
        sink = subprocess.run(["wpctl", "inspect", "@DEFAULT_AUDIO_SINK@"], capture_output=True, text=True).stdout
        sink_name = next((l.split('"')[1] for l in sink.splitlines() if "node.name" in l), None)
        if sink_name and shutil.which("pw-record"):
            procs.start(["pw-record", "-P", "stream.capture.sink=true", "--target", sink_name, "--rate", "48000",
                         "--channels", "1", "--format", "f32", os.path.join(outdir, "synth.wav")],
                        os.path.join(outdir, "record.log"))

        print(GREEN("✔") + f" Voice2Midi -> Surge XT connected ({os.path.basename(patch)[:-4] if patch else 'Init patch'}), MPE")
        marks = []
        if args.simulate:
            print(DIM("simulated singer is performing the session..."))
            v2m_proc.wait()
        else:
            marks = interactive(base, outdir)
            time.sleep(1.0)
    finally:
        procs.stop_all()

    with open(os.path.join(outdir, "session_meta.json"), "w") as f:
        json.dump(dict(base=base, voice=args.voice, simulate=args.simulate, patch=patch,
                       marks_ns=marks, windows_samples=windows), f, indent=1)


def interactive(base, outdir):
    print()
    print(B("Put your EARPHONES on.") + " You will hear a reference tone, a countdown, then sing.")
    print("The synth follows your voice the whole time. " + DIM("Ctrl+C aborts."))
    marks = []
    for i, ex in enumerate(EXERCISES, 1):
        print()
        print(B(CYAN(f"[{i}/{len(EXERCISES)}] {ex['title']}")))
        print("   " + ex["text"])
        if ex["ref"]:
            print("   " + DIM("reference: " + " ".join(nn(base + r) for r in ex["ref"])))
        input(DIM("   press Enter when ready... "))
        if ex["ref"]:
            ref = []
            for r in ex["ref"]:
                ref += tone(base + r, 0.6 if len(ex["ref"]) > 1 else 1.4) + [0.0] * int(0.08 * SR)
            play(ref, os.path.join(outdir, "_ref.wav"))
        for k in (3, 2, 1):
            print(f"\r   {k}...", end="", flush=True)
            time.sleep(0.6)
        start = time.monotonic_ns()
        dur = ex["dur"]
        while True:
            el = (time.monotonic_ns() - start) / 1e9
            if el >= dur:
                break
            filled = int(30 * el / dur)
            label = "QUIET" if ex["id"] == "silence" else "SING"
            print(f"\r   {B(GREEN(label))} [{'#' * filled}{'.' * (30 - filled)}] {dur - el:3.1f}s ", end="", flush=True)
            time.sleep(0.05)
        end = time.monotonic_ns()
        print(f"\r   {B(RED('STOP'))}" + " " * 50)
        marks.append((start, end))
        time.sleep(0.8)
    return marks


# --------------------------------------------------------------------------- analysis
def load_session(outdir):
    meta = json.load(open(os.path.join(outdir, "session_meta.json")))
    sess = json.load(open(os.path.join(outdir, "session.json")))
    sr, lat = sess["sample_rate"], sess["latency_samples"]
    if meta["windows_samples"]:
        windows = [(a / sr, b / sr) for a, b in meta["windows_samples"]]
    else:
        t0 = sess["t0_mono_ns"]
        windows = [((a - t0) / 1e9, (b - t0) / 1e9) for a, b in meta["marks_ns"]]

    # MIDI: musical time = emit time - latency.
    notes, bends, press = [], {}, {}
    open_notes = {}
    for r in csv.DictReader(open(os.path.join(outdir, "midi.csv"))):
        t = (int(r["t_samples"]) - lat) / sr
        b0, b1, b2 = int(r["b0"]), int(r["b1"]), int(r["b2"])
        st, ch = b0 & 0xF0, b0 & 0x0F
        if st == 0x90 and b2 > 0:
            n = dict(on=t, off=None, note=b1, vel=b2, ch=ch)
            notes.append(n)
            open_notes[(ch, b1)] = n
        elif st == 0x80 or (st == 0x90 and b2 == 0):
            n = open_notes.pop((ch, b1), None)
            if n:
                n["off"] = t
        elif st == 0xE0:
            bends.setdefault(ch, []).append((t, ((b2 << 7 | b1) - 8192) / 8192 * sess["bend_range"]))
        elif st == 0xD0:
            press.setdefault(ch, []).append((t, b1))

    # What was actually sung: offline analysis of the recorded mic.
    fcsv = os.path.join(outdir, "input_features.csv")
    subprocess.run([os.path.join(BUILD, "wav2mid"), os.path.join(outdir, "input.wav"), os.path.join(outdir, "offline.mid"),
                    "--csv", fcsv], capture_output=True, check=True)
    frames = [(float(r["time_s"]), float(r["midi"]) if int(r["voiced"]) else None, float(r["level_db"]))
              for r in csv.DictReader(open(fcsv))]
    return meta, sess, windows, notes, bends, press, frames


def analyze(outdir):
    meta, sess, windows, notes, bends, press, frames = load_session(outdir)
    base = meta["base"]
    T = base + 7
    results = []

    def in_win(w, n):
        return w[0] - 0.3 <= n["on"] <= w[1] + 0.8

    def sung(a, b):
        return [m for t, m, _ in frames if a <= t <= b and m is not None]

    def levels(a, b):
        return [l for t, _, l in frames if a <= t <= b]

    def sung_median(n):
        end = n["off"] if n["off"] is not None else n["on"] + 0.3
        s = sung(n["on"] + 0.04, end)
        return statistics.median(s) if s else None

    def add(ex, status, summary, details=()):
        results.append(dict(ex=ex, status=status, summary=summary, details=list(details)))

    def effective_pitch(n):
        # note + median pitch bend while it sounds (in glide mode the pitch moves via bend)
        end = n["off"] if n["off"] is not None else n["on"] + 0.3
        bb = [v for t, v in bends.get(n["ch"], []) if n["on"] + 0.04 <= t <= end]
        return n["note"] + (statistics.median(bb) if bb else 0.0)

    consistent = total = 0
    for n in notes:
        sm = sung_median(n)
        if sm is not None:
            total += 1
            consistent += abs(sm - effective_pitch(n)) <= 0.75

    for ex, w in zip(EXERCISES, windows):
        ns = [n for n in notes if in_win(w, n)]
        names = " ".join(nn(n["note"]) for n in ns) or "-"
        k = len(ns)
        lv = levels(w[0], w[1])
        sang = [m for m in sung(w[0], w[1])]
        d = [f"MIDI notes: {names}"]
        eid = ex["id"]

        if eid == "silence":
            floor = statistics.median(lv) if lv else -120
            d.append(f"noise floor {floor:.1f} dB (gate {sess['gate_db']:.0f} dB)")
            if k:
                add(ex, "FAIL", f"{k} note(s) triggered by noise", d + ["raise the gate: --gate " + str(int(floor + 8))])
            elif floor > sess["gate_db"] - 6:
                add(ex, "WARN", "noise is close to the gate", d)
            else:
                add(ex, "PASS", f"silent, noise floor {floor:.0f} dB", d)
            continue

        if not sang:
            add(ex, "SKIP", "no singing detected in this window", d + ["was the mic muted / too quiet?"])
            continue

        sung_c = statistics.median(sang)
        d.append(f"you sang around {nn(round(sung_c))} ({(sung_c - round(sung_c)) * 100:+.0f} cents)")

        if eid in ("sustain", "vibrato", "crescendo"):
            status = "PASS" if k == 1 else ("WARN" if k == 2 else "FAIL")
            msg = {1: "one continuous note"}.get(k, f"{k} notes (expected 1)")
            if eid == "sustain":
                spread = statistics.pstdev(sang) * 100 if len(sang) > 2 else 0
                d.append(f"your pitch steadiness: ±{spread:.0f} cents; target {nn(T)} -> {(sung_c - T) * 100:+.0f} cents")
            if eid == "vibrato" and ns:
                n = ns[0]
                bb = [v for t, v in bends.get(n["ch"], []) if n["on"] + 0.3 <= t <= (n["off"] or w[1])]
                vs = [m for m in sung(n["on"] + 0.3, n["off"] or w[1])]
                if bb and len(vs) > 10:
                    midi_depth = (max(bb) - min(bb)) / 2 * 100
                    voice_depth = (sorted(vs)[int(len(vs) * .95)] - sorted(vs)[int(len(vs) * .05)]) / 2 * 100
                    d.append(f"vibrato: your voice ±{voice_depth:.0f} cents, MIDI bend ±{midi_depth:.0f} cents")
                    if voice_depth > 15 and not (0.5 < midi_depth / max(voice_depth, 1) < 1.6):
                        status, msg = "FAIL", "vibrato not transmitted faithfully"
                    elif voice_depth <= 15:
                        msg += " (little vibrato in your voice)"
                    else:
                        msg += ", vibrato transmitted"
            if eid == "crescendo" and ns:
                pp = [v for t, v in press.get(ns[0]["ch"], []) if ns[0]["on"] <= t <= (ns[0]["off"] or w[1])]
                lvv = [l for l in lv if l > -70]
                if pp and lvv:
                    voice_range = max(lvv) - min(lvv)
                    d.append(f"loudness: your voice {voice_range:.0f} dB range, MIDI pressure {min(pp)} -> {max(pp)}")
                    if max(pp) - min(pp) >= 40:
                        msg += ", pressure follows loudness"
                    elif voice_range < 12:
                        msg += " (you didn't vary loudness much)"
                    else:
                        status, msg = ("WARN" if status == "PASS" else status), msg + ", pressure range is small"
            add(ex, status, msg, d)
        elif eid == "staccato":
            status = "PASS" if k == 5 else ("WARN" if k in (4, 6) else "FAIL")
            add(ex, status, f"{k}/5 notes", d)
        elif eid == "scale":
            got = [n["note"] for n in ns]
            # compare intervals (you may sing in a different key than the reference)
            exp = [0, 2, 4, 5, 7]
            ok = len(got) == 5 and [g - got[0] for g in got] == exp
            status = "PASS" if ok else ("WARN" if 4 <= len(got) <= 6 else "FAIL")
            add(ex, status, "do-re-mi-fa-sol detected" if ok else f"{len(got)} notes, intervals {[g - got[0] for g in got]}", d)
        elif eid == "dynamics":
            vel = [n["vel"] for n in ns]
            peaks = []
            for n in ns:
                ll = levels(n["on"], n["on"] + 0.15)
                peaks.append(max(ll) if ll else -120)
            d.append(f"velocities {vel}, your attack levels {[round(p) for p in peaks]} dB")
            if k != 3:
                add(ex, "WARN" if k in (2, 4) else "FAIL", f"{k} notes (expected 3)", d)
            elif vel[0] < vel[1] < vel[2]:
                add(ex, "PASS", "velocity follows soft < medium < loud", d)
            elif not (peaks[0] < peaks[1] < peaks[2]):
                add(ex, "WARN", "your 3 notes weren't clearly soft < medium < loud", d)
            else:
                add(ex, "FAIL", "velocity order doesn't match your loudness", d)
        elif eid == "slide":
            if sess["legato"] == "glide":
                status = "PASS" if k == 1 else "WARN"
                add(ex, status, f"{k} note(s); glide mode bends one note", d)
            else:
                add(ex, "PASS" if k >= 1 else "FAIL", f"{k} notes (retrigger mode steps through semitones)", d)

    # Global checks
    stuck = [n for n in notes if n["off"] is None]
    results.append(dict(ex=dict(title="No stuck notes"), status="PASS" if not stuck else "FAIL",
                        summary=f"{len(notes)} notes, all released" if not stuck else f"{len(stuck)} note(s) never released", details=[]))
    pct = 100 * consistent / total if total else 0
    results.append(dict(ex=dict(title="MIDI matches your voice"), status="PASS" if pct >= 90 else ("WARN" if pct >= 75 else "FAIL"),
                        summary=f"{consistent}/{total} notes = the pitch you actually sang ({pct:.0f}%)", details=[]))
    errs = sess["input_errors"] + sess["stalls"]
    results.append(dict(ex=dict(title="Audio input health"), status="PASS" if errs == 0 else "WARN",
                        summary="no read errors or stalls" if errs == 0 else f"{sess['input_errors']} read errors, {sess['stalls']} stalls", details=[]))
    lat_ms = sess["latency_samples"] / sess["sample_rate"] * 1000
    results.append(dict(ex=dict(title="Latency (voice -> synth)"), status="INFO",
                        summary=f"~{lat_ms + 5.3 + 10:.0f} ms = engine {lat_ms:.0f} + synth buffer 5 + audio I/O ~10", details=[]))
    return meta, sess, results


def report(outdir, meta, sess, results):
    icon = {"PASS": GREEN("PASS"), "WARN": YEL("WARN"), "FAIL": RED("FAIL"), "SKIP": YEL("SKIP"), "INFO": CYAN("INFO")}
    print()
    print(B("Voice2Midi vocal test report") + DIM(f"  ({outdir})"))
    for r in results:
        print(f"  {icon[r['status']]}  {r['ex']['title']:<26} {r['summary']}")
        for d in r["details"]:
            print(DIM(f"          {d}"))
    counts = {s: sum(r["status"] == s for r in results) for s in ("PASS", "WARN", "FAIL", "SKIP")}
    overall = "FAIL" if counts["FAIL"] else ("WARN" if counts["WARN"] or counts["SKIP"] else "PASS")
    print()
    print(B("Overall: ") + icon[overall] + f"   ({counts['PASS']} pass, {counts['WARN']} warn, {counts['FAIL']} fail, {counts['SKIP']} skipped)")

    with open(os.path.join(outdir, "report.md"), "w") as f:
        f.write("# Voice2Midi vocal test\n\n")
        f.write(f"- Date: {datetime.datetime.now():%Y-%m-%d %H:%M}\n- Voice: {meta['voice']} (base {nn(meta['base'])})"
                f"{' — simulated singer' if meta['simulate'] else ''}\n")
        f.write(f"- Synth: Surge XT, {os.path.basename(meta['patch'])[:-4] if meta['patch'] else 'Init'} patch, "
                f"{sess['mode'].upper()} / {sess['legato']}\n- Overall: **{overall}**\n\n")
        f.write("| Check | Result | Summary |\n|---|---|---|\n")
        for r in results:
            f.write(f"| {r['ex']['title']} | {r['status']} | {r['summary']} |\n")
        f.write("\n## Details\n\n")
        for r in results:
            if r["details"]:
                f.write(f"**{r['ex']['title']}**\n\n" + "".join(f"- {d}\n" for d in r["details"]) + "\n")
        f.write("Files: `input.wav` (your mic), `synth.wav` (what you heard), `midi.csv` (every MIDI message), "
                "`offline.mid` (offline transcription of your mic).\n")
    print(DIM(f"report: {os.path.join(outdir, 'report.md')}"))
    return overall


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--voice", choices=["low", "high"])
    ap.add_argument("--patch", default="Baritonosaurus Saxus", help="Surge patch name or file ('' = Init)")
    ap.add_argument("--simulate", action="store_true", help="synthetic singer instead of the mic")
    ap.add_argument("--analyze", metavar="DIR", help="only analyse an existing session directory")
    ap.add_argument("v2m_args", nargs="*", help="extra v2m_live arguments after --, e.g. -- --glide --gate -55")
    args = ap.parse_args()

    if args.analyze:
        meta, sess, results = analyze(args.analyze)
        sys.exit(0 if report(args.analyze, meta, sess, results) != "FAIL" else 1)

    if not args.voice:
        if args.simulate:
            args.voice = "low"
        else:
            a = input("Your voice range?  [1] low (male)   [2] high (female/child): ").strip()
            args.voice = "high" if a == "2" else "low"
    outdir = os.path.join(BUILD, "vocal-test", datetime.datetime.now().strftime("%Y%m%d-%H%M%S") + ("-sim" if args.simulate else ""))
    os.makedirs(outdir, exist_ok=True)
    run_session(args, outdir)
    meta, sess, results = analyze(outdir)
    sys.exit(0 if report(outdir, meta, sess, results) != "FAIL" else 1)


if __name__ == "__main__":
    main()
