#!/usr/bin/env python3
"""Score Voice2Midi against labelled recordings of real singing, and tune it.

Standard library only. Runs the offline engine (wav2mid) on every file of a set,
compares the notes it produces with reference notes, and reports how far apart
they are. The same numbers drive a parameter sweep for calibration.

  # 1. build the sets (once)
  tools/v2m_eval.py prepare vocadito eval-data/vocadito-raw     # public dataset, CC BY 4.0
  tools/v2m_eval.py prepare session  ../toneDetector/build/vocal-test/20261119-134417

  # 2. score the current engine
  tools/v2m_eval.py run --out eval-data/results/baseline.json
  tools/v2m_eval.py run --split tune -p sens=0.3 -p gap=60

  # 3. sweep parameters on the tuning split, then confirm on the check split
  tools/v2m_eval.py sweep -g sens=0.2,0.35,0.5,0.65 -g min-note=40,60,90 -g gap=40,70,100
  tools/v2m_eval.py run --split check -p sens=0.35 -p min-note=90

  # 4. compare two runs
  tools/v2m_eval.py compare eval-data/results/baseline.json eval-data/results/new.json

Sets live under eval-data/sets/<name>/manifest.json (eval-data/ is not in git).

Two kinds of reference:
  notes   every note has onset, offset and pitch (vocadito: two annotators per track).
  count   an exercise from tools/vocal_test.py with a known number of notes
          (your own voice; no exact timing, so it is scored on note count only).

Note metrics follow the usual transcription conventions (as in mir_eval):
  a note matches when its onset is within 50 ms and its pitch within 50 cents;
  "with offset" also needs the offset within max(50 ms, 20% of the note length).
  Matching is a maximum bipartite matching, so one note is never counted twice.
"""
import argparse
import array
import concurrent.futures as cf
import csv
import datetime
import hashlib
import itertools
import json
import math
import os
import re
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "eval-data")
SETS = os.path.join(DATA, "sets")
RESULTS = os.path.join(DATA, "results")

ONSET_TOL = 0.05      # s
PITCH_TOL = 0.5       # semitones (50 cents)
OFFSET_RATIO = 0.2
OFFSET_MIN = 0.05     # s

# Engine parameters that the evaluator may pass to wav2mid (name -> flag).
PARAMS = {
    "preset": "--preset", "mode": "--mode", "legato": "--legato", "gate": "--gate",
    "sens": "--sens", "strict": "--strict", "min-note": "--min-note", "gap": "--gap", "lookahead": "--lookahead",
    "min-hz": "--min-hz", "max-hz": "--max-hz", "a4": "--a4", "block": "--block",
    "auto-tune": "--auto-tune", "live": "--live",
}
# Parameters that are switches: live=1 appends the flag, live=0 leaves it out.
SWITCHES = {"live"}

# A file is "off grid" when its reference notes sit this far from equal temperament.
OFF_GRID_CENTS = 20.0
ENV_HOP = 0.01      # s, step of the loudness envelope and of the dynamics comparison

# gate: fidelity/note key -> (+1 if higher is better, -1 if lower is better, allowed loss).
GATE_RULES = {
    "fidelity": {"cents_median": (-1, 1.0), "cents_p90": (-1, 3.0), "coverage": (1, 0.01),
                 "dyn_corr": (1, 0.02), "vel_corr": (1, 0.05)},
    "notes": {"f_onset_pitch": (1, 0.02)},
    "counts": {"abs_count_error": (-1, 2)},
}
# Scoring is on the note sequence, so default to plain retriggered notes.
DEFAULT_PARAMS = {"mode": "mpe", "legato": "retrigger"}

# Exercises of tools/vocal_test.py with a definite number of notes.
EXERCISE_COUNTS = {"silence": 0, "sustain": 1, "staccato": 5, "scale": 5,
                   "vibrato": 1, "crescendo": 1, "dynamics": 3}
EXERCISE_ORDER = ["silence", "sustain", "staccato", "scale", "vibrato", "crescendo", "dynamics", "slide"]


def hz_to_midi(f):
    return 69.0 + 12.0 * math.log2(f / 440.0)


def find_wav2mid(explicit=None):
    cands = [explicit, os.environ.get("V2M_WAV2MID"), os.path.join(ROOT, "build", "wav2mid"),
             shutil.which("wav2mid")]
    for c in cands:
        if c and os.path.isfile(c) and os.access(c, os.X_OK):
            return c
    sys.exit("wav2mid not found: build it (cmake --build build --target wav2mid), "
             "or pass --wav2mid PATH / set V2M_WAV2MID")


# --------------------------------------------------------------------------- prepare
def read_vocadito_notes(path):
    notes = []
    with open(path) as f:
        for row in csv.reader(f):
            if len(row) < 3 or not row[0].strip():
                continue
            on, hz, dur = float(row[0]), float(row[1]), float(row[2])
            if hz > 0 and dur > 0:
                notes.append([round(on, 6), round(on + dur, 6), round(hz_to_midi(hz), 4)])
    notes.sort()
    return notes


def split_for(key, check_every=3):
    """Deterministic split by a key (singer), so no singer is in both halves."""
    h = int(hashlib.sha1(key.encode()).hexdigest(), 16)
    return "check" if h % check_every == 0 else "tune"


def prepare_vocadito(raw):
    raw = os.path.abspath(raw)
    meta = {}
    mpath = os.path.join(raw, "vocadito_metadata.csv")
    if os.path.exists(mpath):
        with open(mpath) as f:
            for r in csv.DictReader(f):
                meta[r["track_id"]] = r
    items = []
    for name in sorted(os.listdir(os.path.join(raw, "Audio")), key=lambda n: int(re.sub(r"\D", "", n) or 0)):
        m = re.match(r"vocadito_(\d+)\.wav$", name)
        if not m:
            continue
        tid = m.group(1)
        notes_dir = os.path.join(raw, "Annotations", "Notes")
        a1 = os.path.join(notes_dir, f"vocadito_{tid}_notesA1.csv")
        a2 = os.path.join(notes_dir, f"vocadito_{tid}_notesA2.csv")
        if not os.path.exists(a1):
            continue
        singer = meta.get(tid, {}).get("singer_id", f"track{tid}")
        item = dict(id=f"vocadito_{tid}", wav=os.path.join(raw, "Audio", name), kind="notes",
                    singer=singer, split=split_for(singer), ref=read_vocadito_notes(a1))
        if os.path.exists(a2):
            item["ref_alt"] = read_vocadito_notes(a2)
        items.append(item)
    write_set("vocadito", items, source=raw, license="CC BY 4.0 (Bittner et al., vocadito, Zenodo 5578807)")


def read_riff(path):
    """Return (fmt chunk body, data bytes). Handles PCM and float WAV (the wave module does not)."""
    with open(path, "rb") as f:
        b = f.read()
    if b[:4] != b"RIFF" or b[8:12] != b"WAVE":
        sys.exit(f"not a WAV file: {path}")
    pos, fmt, data = 12, None, None
    while pos + 8 <= len(b):
        cid, size = b[pos:pos + 4], struct.unpack("<I", b[pos + 4:pos + 8])[0]
        body = b[pos + 8:pos + 8 + size]
        if cid == b"fmt ":
            fmt = body
        elif cid == b"data":
            data = body
        pos += 8 + size + (size & 1)
    if fmt is None or data is None:
        sys.exit(f"WAV without fmt/data chunk: {path}")
    return fmt, data


def write_riff(path, fmt, data):
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 4 + 8 + len(fmt) + 8 + len(data)) + b"WAVE")
        f.write(b"fmt " + struct.pack("<I", len(fmt)) + fmt)
        f.write(b"data" + struct.pack("<I", len(data)) + data)


def prepare_session(sdir, name=None, pad_after=0.3, target_peak_db=-6.0):
    sdir = os.path.abspath(sdir)
    sess = json.load(open(os.path.join(sdir, "session.json")))
    meta = json.load(open(os.path.join(sdir, "session_meta.json")))
    if meta.get("simulate"):
        print("note: this is a simulated-singer session")
    fmt_chunk, pcm = read_riff(os.path.join(sdir, "input.wav"))
    ch, sr = struct.unpack("<HI", fmt_chunk[2:8])
    sw = struct.unpack("<H", fmt_chunk[14:16])[0] // 8
    n = len(pcm) // (ch * sw)
    if meta.get("windows_samples"):
        windows = [(a / sr, b / sr) for a, b in meta["windows_samples"]]
    else:
        t0 = sess["t0_mono_ns"]
        windows = [((a - t0) / 1e9, (b - t0) / 1e9) for a, b in meta["marks_ns"]]
    name = name or "session-" + os.path.basename(sdir.rstrip("/"))
    out = os.path.join(SETS, name)
    os.makedirs(out, exist_ok=True)
    frame = ch * sw
    # Raw mic takes are often far below the engine's gate (this rig peaked near -57 dBFS),
    # which tools/vocal_test.py fixes with auto-level. Do the same: one gain for the whole
    # session, so soft and loud exercises keep their relative level.
    fmt_tag = struct.unpack("<H", fmt_chunk[0:2])[0]
    gain_db = 0.0
    set_params = {}
    if fmt_tag == 3 and sw == 4:
        samples = array.array("f")
        samples.frombytes(pcm[:len(pcm) - len(pcm) % 4])
        peak = max((abs(x) for x in samples), default=0.0)
        if peak > 0:
            gain_db = max(0.0, min(50.0, target_peak_db - 20 * math.log10(peak)))
            g = 10 ** (gain_db / 20)
            samples = array.array("f", (x * g for x in samples))
            pcm = samples.tobytes()
        print(f"session peak {20 * math.log10(peak) if peak else -999:.1f} dBFS -> gain {gain_db:+.1f} dB")
        # Gate from the room noise (the "silence" exercise), after gain: 95th percentile
        # of 10 ms RMS frames + 8 dB, like the auto-level gate of tools/vocal_test.py.
        if windows:
            a, b = windows[0]
            seg = samples[int(a * sr) * ch:int(b * sr) * ch]
            hop = max(1, int(0.01 * sr) * ch)
            lv = sorted(10 * math.log10(max(1e-12, sum(x * x for x in seg[i:i + hop]) / hop))
                        for i in range(0, len(seg) - hop, hop))
            if lv:
                floor = lv[int(0.95 * (len(lv) - 1))]
                gate = max(-60.0, min(-30.0, floor + 8.0))
                set_params["gate"] = round(gate, 1)
                print(f"room noise p95 {floor:.1f} dB -> gate {gate:.1f} dB")
    elif fmt_tag != 3:
        print("note: PCM session, left at its recorded level")
    items = []
    for ex, (a, b) in zip(EXERCISE_ORDER, windows):
        if ex not in EXERCISE_COUNTS:
            continue
        s0 = max(0, int(a * sr))
        s1 = min(n, int((b + pad_after) * sr))
        path = os.path.join(out, f"{ex}.wav")
        write_riff(path, fmt_chunk, pcm[s0 * frame:s1 * frame])
        items.append(dict(id=f"{name}/{ex}", wav=path, kind="count", expected=EXERCISE_COUNTS[ex],
                          exercise=ex, singer=name, split="all"))
    write_set(name, items, source=sdir, voice=meta.get("voice"), gain_db=round(gain_db, 1), params=set_params)


def write_set(name, items, **info):
    out = os.path.join(SETS, name)
    os.makedirs(out, exist_ok=True)
    doc = dict(name=name, created=datetime.datetime.now().isoformat(timespec="seconds"), items=items, **info)
    with open(os.path.join(out, "manifest.json"), "w") as f:
        json.dump(doc, f, indent=1)
    kinds = {}
    for it in items:
        kinds[it["kind"]] = kinds.get(it["kind"], 0) + 1
    print(f"wrote {os.path.join(out, 'manifest.json')}: {len(items)} items {kinds}")


def load_sets(names):
    if not os.path.isdir(SETS):
        sys.exit("no sets yet: run  tools/v2m_eval.py prepare ...")
    names = names or sorted(d for d in os.listdir(SETS) if os.path.exists(os.path.join(SETS, d, "manifest.json")))
    items = []
    for n in names:
        doc = json.load(open(os.path.join(SETS, n, "manifest.json")))
        for it in doc["items"]:
            it["set"] = n
            it["set_params"] = doc.get("params", {})
            items.append(it)
    return items


# --------------------------------------------------------------------------- MIDI
def parse_midi(data):
    """Standard MIDI file -> [(time_s, status, data1, data2)], channel messages only, in time order."""
    if data[:4] != b"MThd":
        raise ValueError("not a MIDI file")
    hlen, _, ntracks, division = struct.unpack(">IHHH", data[4:14])
    if division & 0x8000:
        raise ValueError("SMPTE time division is not supported")
    pos = 8 + hlen

    def vlq(i):
        v = 0
        while True:
            v = (v << 7) | (data[i] & 0x7F)
            i += 1
            if not data[i - 1] & 0x80:
                return v, i

    events, tempos = [], [(0, 500000)]
    for _ in range(ntracks):
        if data[pos:pos + 4] != b"MTrk":
            raise ValueError("missing track chunk")
        end = pos + 8 + struct.unpack(">I", data[pos + 4:pos + 8])[0]
        i, tick, status = pos + 8, 0, 0
        while i < end:
            delta, i = vlq(i)
            tick += delta
            if data[i] == 0xFF:
                kind = data[i + 1]
                n, i = vlq(i + 2)
                if kind == 0x51:
                    tempos.append((tick, int.from_bytes(data[i:i + n], "big")))
                i += n
                continue
            if data[i] in (0xF0, 0xF7):
                n, i = vlq(i + 1)
                i += n
                continue
            if data[i] & 0x80:
                status = data[i]
                i += 1
            if not status:
                raise ValueError("data byte without a status")
            size = 1 if status & 0xF0 in (0xC0, 0xD0) else 2
            events.append((tick, status, data[i], data[i + 1] if size == 2 else 0))
            i += size
        pos = end
    events.sort(key=lambda e: e[0])  # stable: keeps the order of simultaneous events
    tempos.sort(key=lambda t: t[0])
    out, k, last_tick, now, tempo = [], 0, 0, 0.0, 500000
    for tick, status, d1, d2 in events:
        while k < len(tempos) and tempos[k][0] <= tick:
            now += (tempos[k][0] - last_tick) * tempo / 1e6 / division
            last_tick, tempo = tempos[k]
            k += 1
        out.append((now + (tick - last_tick) * tempo / 1e6 / division, status, d1, d2))
    return out


def sample_midi(events, times):
    """What a synth would be playing at each of the ascending times: None, or
    (pitch in MIDI semitones including bend, dynamics 0..127 or None). With
    overlapping notes, the latest one. Bend range comes from RPN 0 (default 2)."""
    ch = [dict(bend=0, range=2.0, rpn=[127, 127], dyn=None) for _ in range(16)]
    on, out, k = [], [], 0
    for t in times:
        while k < len(events) and events[k][0] <= t + 1e-9:
            _, status, d1, d2 = events[k]
            k += 1
            kind, c = status & 0xF0, status & 0x0F
            s = ch[c]
            if kind == 0x90 and d2 > 0:
                on.append((c, d1))
            elif kind in (0x80, 0x90):
                if (c, d1) in on:
                    on.remove((c, d1))
            elif kind == 0xE0:
                s["bend"] = (d1 | d2 << 7) - 8192
            elif kind == 0xD0:
                s["dyn"] = d1
            elif kind == 0xB0:
                if d1 == 101:
                    s["rpn"][0] = d2
                elif d1 == 100:
                    s["rpn"][1] = d2
                elif d1 == 6 and s["rpn"] == [0, 0]:
                    s["range"] = float(d2)
                elif d1 == 11:
                    s["dyn"] = d2
        if on:
            c, note = on[-1]
            out.append((note + ch[c]["bend"] / 8192.0 * ch[c]["range"], ch[c]["dyn"]))
        else:
            out.append(None)
    return out


# --------------------------------------------------------------------------- fidelity
def read_f0(path):
    """vocadito f0 annotation: time_s,Hz with 0 = unvoiced."""
    out = []
    with open(path) as f:
        for row in csv.reader(f):
            if len(row) >= 2 and row[0].strip():
                out.append((float(row[0]), float(row[1])))
    return out


def f0_path(item):
    if item.get("f0"):
        return item["f0"]
    stem = os.path.splitext(os.path.basename(item["wav"]))[0]
    p = os.path.join(os.path.dirname(os.path.dirname(item["wav"])), "Annotations", "F0", stem + "_f0.csv")
    return p if os.path.exists(p) else None


def pitch_fidelity(f0, events):
    """Error in cents between the sung f0 and note + bend, on voiced frames."""
    voiced = [(t, hz) for t, hz in f0 if hz > 0]
    heard = sample_midi(events, [t for t, _ in voiced])
    err = [100.0 * abs(h[0] - hz_to_midi(hz)) for (_, hz), h in zip(voiced, heard) if h]
    return dict(voiced=len(voiced), covered=len(err), cents=err)


def loudness_envelope(path):
    """Level in dB of the first channel, 30 ms windows every ENV_HOP."""
    fmt, data = read_riff(path)
    tag, channels, sr = struct.unpack("<HHI", fmt[:8])
    bits = struct.unpack("<H", fmt[14:16])[0]
    if tag == 0xFFFE:
        tag = struct.unpack("<H", fmt[24:26])[0]
    width = bits // 8
    data = data[:len(data) - len(data) % (width * channels)]
    if (tag, bits) in ((3, 32), (1, 16), (1, 32)):
        x = array.array("f" if tag == 3 else "h" if bits == 16 else "i")
        x.frombytes(data)
        full = 1.0 if tag == 3 else float(1 << (bits - 1))
        x = x[::channels]
    elif (tag, bits) == (1, 24):
        x = [int.from_bytes(data[i:i + 3], "little", signed=True) for i in range(0, len(data), 3 * channels)]
        full = float(1 << 23)
    else:
        raise ValueError(f"unsupported WAV format {tag}/{bits} bit: {path}")
    hop = max(1, int(round(ENV_HOP * sr)))
    power = [sum(v * v for v in x[i:i + hop]) for i in range(0, len(x), hop)]
    out = []
    for i in range(len(power)):
        w = power[max(0, i - 1):i + 2]
        out.append(10 * math.log10(max(1e-12, sum(w) / (len(w) * hop) / full ** 2)))
    return out


def pearson(a, b):
    if len(a) < 3:
        return None
    ma, mb = sum(a) / len(a), sum(b) / len(b)
    va = sum((x - ma) ** 2 for x in a)
    vb = sum((y - mb) ** 2 for y in b)
    if va <= 1e-12 or vb <= 1e-12:
        return 0.0  # a flat line follows nothing
    return sum((x - ma) * (y - mb) for x, y in zip(a, b)) / math.sqrt(va * vb)


def dynamics_fidelity(env, events):
    """Correlation of the MIDI dynamics with the audio loudness: pressure (or CC11)
    over sounding frames, and velocity against the level at each onset."""
    heard = sample_midi(events, [(i + 0.5) * ENV_HOP for i in range(len(env))])
    pairs = [(h[1], level) for h, level in zip(heard, env) if h and h[1] is not None]
    onsets = []
    for t, status, _, vel in events:
        if status & 0xF0 == 0x90 and vel > 0:
            i = int(t / ENV_HOP)
            window = env[i:i + 6]
            if window:
                onsets.append((vel, max(window)))
    return dict(dyn_corr=pearson([p[0] for p in pairs], [p[1] for p in pairs]),
                vel_corr=pearson([o[0] for o in onsets], [o[1] for o in onsets]) if len(onsets) >= 5 else None)


def aggregate_fidelity(rows):
    """Cents are pooled over all voiced frames; correlations are the median file."""
    out = {}
    voiced = sum(r.get("voiced", 0) for r in rows)
    if voiced:
        err = [x for r in rows for x in r.get("cents", [])]
        out.update(cents_median=round(pct(err, 0.5), 2) if err else None,
                   cents_p90=round(pct(err, 0.9), 2) if err else None,
                   coverage=round(sum(r.get("covered", 0) for r in rows) / voiced, 4))
    for key in ("dyn_corr", "vel_corr"):
        vals = [r[key] for r in rows if r.get(key) is not None]
        if vals:
            out[key] = round(statistics.median(vals), 4)
    return out


def tuning_offset(ref):
    """Circular mean distance (cents, -50..50) of the reference pitches from the grid."""
    s = sum(math.sin(2 * math.pi * n[2]) for n in ref)
    c = sum(math.cos(2 * math.pi * n[2]) for n in ref)
    return 100.0 * math.atan2(s, c) / (2 * math.pi)


# --------------------------------------------------------------------------- engine
def engine_args(params):
    args = []
    for k, v in params.items():
        if k not in SWITCHES:
            args += [PARAMS[k], str(v)]
        elif str(v).lower() not in ("0", "false", "off"):
            args.append(PARAMS[k])
    return args


def run_engine(wav2mid, wav, params):
    """Returns (notes, latency_ms, MIDI events)."""
    with tempfile.TemporaryDirectory(prefix="v2m-eval-") as td:
        cmd = [wav2mid, wav, os.path.join(td, "o.mid"), "--quiet", "--notes", os.path.join(td, "n.csv")]
        cmd += engine_args(params)
        p = subprocess.run(cmd, capture_output=True, text=True)
        if p.returncode != 0:
            raise RuntimeError(f"wav2mid failed on {wav}: {p.stderr.strip() or p.stdout.strip()}")
        m = re.search(r"latency (\d+) samples \(([\d.]+) ms\)", p.stdout)
        notes = []
        with open(os.path.join(td, "n.csv")) as f:
            for r in csv.DictReader(f):
                notes.append([float(r["onset_s"]), float(r["offset_s"]), float(r["note"])])
        notes.sort()
        with open(os.path.join(td, "o.mid"), "rb") as f:
            events = parse_midi(f.read())
        return notes, (float(m.group(2)) if m else None), events


# --------------------------------------------------------------------------- metrics
def max_matching(adj, n_left):
    """Kuhn's augmenting paths. adj[i] = list of right indices. Returns pairs."""
    match_r = {}

    def try_assign(i, seen):
        for j in adj[i]:
            if j in seen:
                continue
            seen.add(j)
            if j not in match_r or try_assign(match_r[j], seen):
                match_r[j] = i
                return True
        return False

    sys.setrecursionlimit(max(1000, 4 * n_left + 100))
    for i in range(n_left):
        try_assign(i, set())
    return [(i, j) for j, i in match_r.items()]


def match(ref, est, pitch=True, offset=False):
    adj = []
    for r in ref:
        row = []
        for j, e in enumerate(est):
            if abs(e[0] - r[0]) > ONSET_TOL:
                continue
            if pitch and abs(e[2] - r[2]) > PITCH_TOL:
                continue
            if offset and abs(e[1] - r[1]) > max(OFFSET_MIN, OFFSET_RATIO * (r[1] - r[0])):
                continue
            row.append(j)
        adj.append(row)
    return max_matching(adj, len(ref))


def prf(n_match, n_ref, n_est):
    p = n_match / n_est if n_est else (1.0 if n_ref == 0 else 0.0)
    r = n_match / n_ref if n_ref else (1.0 if n_est == 0 else 0.0)
    f = 2 * p * r / (p + r) if p + r else 0.0
    return p, r, f


def score_notes(ref, est):
    """Counts for one file; aggregate() turns them into rates."""
    m_on_pitch = match(ref, est)
    m_full = match(ref, est, offset=True)
    m_on = match(ref, est, pitch=False)
    # Fragmentation: estimated onsets inside each reference note.
    inside = [sum(1 for e in est if r[0] - ONSET_TOL <= e[0] < r[1]) for r in ref]
    # Spurious: estimated notes that overlap no reference note at all.
    spurious = sum(1 for e in est if not any(e[0] < r[1] and r[0] < e[1] for r in ref))
    onset_err = [est[j][0] - ref[i][0] for i, j in m_on_pitch]
    pitch_err = [est[j][2] - ref[i][2] for i, j in m_on]
    octave = sum(1 for d in pitch_err if abs(abs(d) - 12) <= PITCH_TOL)
    dur = max([n[1] for n in ref + est] + [0.0])
    return dict(n_ref=len(ref), n_est=len(est), m_on_pitch=len(m_on_pitch), m_full=len(m_full),
                m_on=len(m_on), split=sum(1 for k in inside if k >= 2), extra_inside=sum(max(0, k - 1) for k in inside),
                missed=sum(1 for k in inside if k == 0), spurious=spurious, octave=octave,
                onset_err=onset_err, pitch_err=pitch_err, dur=dur)


def pct(xs, q):
    if not xs:
        return None
    xs = sorted(xs)
    k = (len(xs) - 1) * q
    lo, hi = math.floor(k), math.ceil(k)
    return xs[lo] + (xs[hi] - xs[lo]) * (k - lo)


def aggregate(rows):
    """rows: per-file score dicts of kind 'notes'. Micro-averaged (pooled counts)."""
    if not rows:
        return {}
    s = lambda k: sum(r[k] for r in rows)
    n_ref, n_est = s("n_ref"), s("n_est")
    minutes = s("dur") / 60.0 or 1.0
    on_err = [x for r in rows for x in r["onset_err"]]
    p_err = [x for r in rows for x in r["pitch_err"]]
    out = {}
    for key, name in (("m_on_pitch", "f_onset_pitch"), ("m_full", "f_with_offset"), ("m_on", "f_onset_only")):
        p, r, f = prf(s(key), n_ref, n_est)
        out[name] = round(f, 4)
        if key == "m_on_pitch":
            out["precision"], out["recall"] = round(p, 4), round(r, 4)
    out.update(
        files=len(rows), ref_notes=n_ref, est_notes=n_est, est_per_ref=round(n_est / n_ref, 3) if n_ref else None,
        split_rate=round(s("split") / n_ref, 4) if n_ref else None,
        missed_rate=round(s("missed") / n_ref, 4) if n_ref else None,
        spurious_per_min=round(s("spurious") / minutes, 2),
        octave_rate=round(s("octave") / max(1, s("m_on")), 4),
        onset_err_ms_median=round(1000 * pct(on_err, 0.5), 1) if on_err else None,
        onset_err_ms_p90abs=round(1000 * pct([abs(x) for x in on_err], 0.9), 1) if on_err else None,
        pitch_err_cents_median_abs=round(100 * pct([abs(x) for x in p_err if abs(x) <= PITCH_TOL], 0.5), 1)
        if p_err else None,
    )
    return out


def aggregate_counts(rows):
    if not rows:
        return {}
    exact = sum(1 for r in rows if r["got"] == r["expected"])
    return dict(exercises=len(rows), exact=exact, abs_count_error=sum(abs(r["got"] - r["expected"]) for r in rows),
                detail={r["exercise"]: f'{r["got"]}/{r["expected"]}' for r in rows})


# --------------------------------------------------------------------------- run
def evaluate(items, params, wav2mid, jobs, with_ceiling=True):
    full = dict(DEFAULT_PARAMS, **params)

    def one(it):
        # Per-set defaults (e.g. a session's gate) < parameters given on the command line.
        est, lat, midi = run_engine(wav2mid, it["wav"], dict(DEFAULT_PARAMS, **it.get("set_params", {}), **params))
        row = dict(id=it["id"], set=it["set"], kind=it["kind"], split=it.get("split"), latency_ms=lat)
        if with_ceiling:  # a sweep ranks by notes only, so skip the slower fidelity work there
            f0 = f0_path(it)
            if f0:
                row.update(pitch_fidelity(read_f0(f0), midi))
            row.update(dynamics_fidelity(loudness_envelope(it["wav"]), midi))
        if it["kind"] == "notes":
            row["tuning_cents"] = round(tuning_offset(it["ref"]), 1)
            row.update(score_notes(it["ref"], est))
            if with_ceiling and it.get("ref_alt"):
                row["ceiling"] = score_notes(it["ref"], it["ref_alt"])
        else:
            row.update(got=len(est), expected=it["expected"], exercise=it.get("exercise", it["id"]))
        return row

    with cf.ThreadPoolExecutor(max_workers=jobs) as ex:
        rows = list(ex.map(one, items))
    note_rows = [r for r in rows if r["kind"] == "notes"]
    summary = dict(params=full, latency_ms=next((r["latency_ms"] for r in rows if r["latency_ms"]), None))
    by_set = {}
    for r in rows:
        by_set.setdefault(r["set"], []).append(r)
    summary["sets"] = {}
    for name, rs in by_set.items():
        nr = [r for r in rs if r["kind"] == "notes"]
        cr = [r for r in rs if r["kind"] == "count"]
        entry = {}
        if nr:
            entry["notes"] = aggregate(nr)
            ceil = [r["ceiling"] for r in nr if "ceiling" in r]
            if ceil:
                entry["annotator_agreement"] = {k: v for k, v in aggregate(ceil).items()
                                                if k in ("f_onset_pitch", "f_with_offset", "f_onset_only")}
        if cr:
            entry["counts"] = aggregate_counts(cr)
        if nr:
            groups = {"in_tune": [r for r in nr if abs(r["tuning_cents"]) <= OFF_GRID_CENTS],
                      "off_grid": [r for r in nr if abs(r["tuning_cents"]) > OFF_GRID_CENTS]}
            entry["by_tuning"] = {g: dict(files=len(v), f_onset_pitch=aggregate(v)["f_onset_pitch"])
                                  for g, v in groups.items() if v}
        fidelity = aggregate_fidelity(rs)
        if fidelity:
            entry["fidelity"] = fidelity
        summary["sets"][name] = entry
    summary["objective"] = objective(summary)
    return summary, rows


def objective(summary):
    """One number to rank sweep points: mean onset+pitch F over note sets,
    minus a penalty for count errors on exercise sets."""
    fs = [e["notes"]["f_onset_pitch"] for e in summary["sets"].values() if "notes" in e]
    errs = [e["counts"]["abs_count_error"] / max(1, e["counts"]["exercises"]) for e in summary["sets"].values()
            if "counts" in e]
    score = statistics.mean(fs) if fs else 0.0
    if errs:
        score -= 0.02 * statistics.mean(errs)
    return round(score, 4)


def select(items, sets, split):
    if split in ("tune", "check"):
        items = [it for it in items if it.get("split") in (split, "all")]
    return items


def parse_params(pairs):
    out = {}
    for p in pairs or []:
        k, _, v = p.partition("=")
        if k not in PARAMS or not v:
            sys.exit(f"bad -p {p!r}; known: {', '.join(PARAMS)}")
        out[k] = v
    return out


def print_summary(summary, title=""):
    if title:
        print(f"\n== {title}")
    ps = " ".join(f"{k}={v}" for k, v in summary["params"].items())
    print(f"params: {ps}   latency {summary['latency_ms']} ms   objective {summary['objective']}")
    for name, e in summary["sets"].items():
        if "notes" in e:
            n = e["notes"]
            print(f"  [{name}] {n['files']} files, {n['ref_notes']} ref notes -> {n['est_notes']} est "
                  f"({n['est_per_ref']}x)")
            print(f"    F onset+pitch {n['f_onset_pitch']:.3f}  (P {n['precision']:.3f} R {n['recall']:.3f})   "
                  f"F onset only {n['f_onset_only']:.3f}   F with offset {n['f_with_offset']:.3f}")
            print(f"    split {100 * n['split_rate']:.1f}% of notes   missed {100 * n['missed_rate']:.1f}%   "
                  f"spurious {n['spurious_per_min']}/min   octave errors {100 * n['octave_rate']:.1f}%")
            print(f"    onset error median {n['onset_err_ms_median']} ms, p90 |err| {n['onset_err_ms_p90abs']} ms   "
                  f"pitch |err| median {n['pitch_err_cents_median_abs']} cents")
            if "annotator_agreement" in e:
                a = e["annotator_agreement"]
                print(f"    (annotator 2 vs 1: F onset+pitch {a['f_onset_pitch']:.3f}, "
                      f"onset only {a['f_onset_only']:.3f}, with offset {a['f_with_offset']:.3f})")
        if "counts" in e:
            c = e["counts"]
            det = "  ".join(f"{k} {v}" for k, v in c["detail"].items())
            print(f"  [{name}] exercises exact {c['exact']}/{c['exercises']}, count error {c['abs_count_error']}:  {det}")
        if "by_tuning" in e:
            print("    by singer tuning: " + "   ".join(
                f"{g} {v['files']} files F {v['f_onset_pitch']:.3f}" for g, v in e["by_tuning"].items()))
        if "fidelity" in e:
            f = e["fidelity"]
            if "coverage" in f:
                print(f"    [{name}] pitch follows voice: median {f['cents_median']} cents, p90 {f['cents_p90']} cents, "
                      f"covers {100 * f['coverage']:.1f}% of voiced time")
            print(f"    [{name}] dynamics follow loudness (median file r): pressure {f.get('dyn_corr')}, "
                  f"velocity {f.get('vel_corr')}")


def save(doc, out):
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "w") as f:
        json.dump(doc, f, indent=1)
    print(f"saved {out}")


def git_rev():
    try:
        return subprocess.run(["git", "-C", ROOT, "rev-parse", "--short", "HEAD"], capture_output=True,
                              text=True).stdout.strip() + (
            "+dirty" if subprocess.run(["git", "-C", ROOT, "status", "--porcelain", "--untracked-files=no"],
                                       capture_output=True, text=True).stdout.strip() else "")
    except OSError:
        return None


def cmd_run(a):
    items = select(load_sets(a.set), a.set, a.split)
    summary, rows = evaluate(items, parse_params(a.param), find_wav2mid(a.wav2mid), a.jobs)
    print_summary(summary, f"split {a.split}")
    if a.per_file:
        for r in rows:
            if r["kind"] == "notes":
                f = prf(r["m_on_pitch"], r["n_ref"], r["n_est"])[2]
                print(f"    {r['id']:<16} ref {r['n_ref']:>3} est {r['n_est']:>3}  F {f:.3f}  split {r['split']}")
    out = a.out or os.path.join(RESULTS, datetime.datetime.now().strftime("run-%Y%m%d-%H%M%S.json"))
    save(dict(kind="run", split=a.split, git=git_rev(), summary=summary,
              rows=[{k: v for k, v in r.items() if k not in ("onset_err", "pitch_err", "ceiling", "cents")}
                    for r in rows]), out)


def cmd_sweep(a):
    items = select(load_sets(a.set), a.set, a.split)
    wav2mid = find_wav2mid(a.wav2mid)
    base = parse_params(a.param)
    grid = []
    for g in a.grid or []:
        k, _, vs = g.partition("=")
        if k not in PARAMS or not vs:
            sys.exit(f"bad -g {g!r}")
        grid.append((k, vs.split(",")))
    if not grid:
        sys.exit("give at least one -g name=v1,v2,...")
    combos = list(itertools.product(*[vs for _, vs in grid]))
    print(f"{len(combos)} combinations x {len(items)} files (split {a.split})")
    results = []
    for i, combo in enumerate(combos, 1):
        params = dict(base, **{k: v for (k, _), v in zip(grid, combo)})
        summary, _ = evaluate(items, params, wav2mid, a.jobs, with_ceiling=False)
        results.append(summary)
        tag = " ".join(f"{k}={v}" for (k, _), v in zip(grid, combo))
        print(f"  [{i}/{len(combos)}] {tag:<40} objective {summary['objective']:.4f}", flush=True)
    results.sort(key=lambda s: -s["objective"])
    print("\nbest:")
    for s in results[:a.top]:
        print_summary(s)
    out = a.out or os.path.join(RESULTS, datetime.datetime.now().strftime("sweep-%Y%m%d-%H%M%S.json"))
    save(dict(kind="sweep", split=a.split, git=git_rev(), grid=dict(grid), base=base, results=results), out)
    print("\nconfirm the winner on held-out singers:  tools/v2m_eval.py run --split check "
          + " ".join(f"-p {k}={v}" for k, v in results[0]["params"].items() if k not in DEFAULT_PARAMS))


def cmd_compare(a):
    docs = [json.load(open(p)) for p in (a.a, a.b)]
    sums = [d["summary"] if d["kind"] == "run" else d["results"][0] for d in docs]
    keys = ["f_onset_pitch", "precision", "recall", "f_onset_only", "f_with_offset", "est_per_ref", "split_rate",
            "missed_rate", "spurious_per_min", "octave_rate", "onset_err_ms_p90abs"]
    for name in sorted(set(sums[0]["sets"]) | set(sums[1]["sets"])):
        e0, e1 = sums[0]["sets"].get(name, {}), sums[1]["sets"].get(name, {})
        print(f"[{name}]")
        if "notes" in e0 or "notes" in e1:
            for k in keys:
                v0, v1 = e0.get("notes", {}).get(k), e1.get("notes", {}).get(k)
                d = f"{v1 - v0:+.4g}" if isinstance(v0, (int, float)) and isinstance(v1, (int, float)) else ""
                print(f"  {k:<22} {str(v0):>10} -> {str(v1):<10} {d}")
        if "counts" in e0 or "counts" in e1:
            print(f"  count error {e0.get('counts', {}).get('abs_count_error')} -> "
                  f"{e1.get('counts', {}).get('abs_count_error')}")
        for k in GATE_RULES["fidelity"]:
            v0, v1 = e0.get("fidelity", {}).get(k), e1.get("fidelity", {}).get(k)
            if v0 is not None or v1 is not None:
                print(f"  {k:<22} {str(v0):>10} -> {str(v1):<10}")
    print(f"objective {sums[0]['objective']} -> {sums[1]['objective']}")


def gate_check(base, new):
    """Compare two saved runs. Returns (report lines, regressions); raises
    ValueError when they cannot be compared."""
    for doc in (base, new):
        if not isinstance(doc, dict) or doc.get("kind") != "run":
            raise ValueError("both files must be saved by `run`")
    if base.get("split") != new.get("split"):
        raise ValueError(f"different splits: {base.get('split')} and {new.get('split')}")
    ids = [sorted(r["id"] for r in d["rows"]) for d in (base, new)]
    if ids[0] != ids[1]:
        raise ValueError("the runs did not score the same files")
    lines, bad, checked = [], [], 0
    for name, e0 in base["summary"]["sets"].items():
        e1 = new["summary"]["sets"].get(name, {})
        for group, rules in GATE_RULES.items():
            for key, (sign, tol) in rules.items():
                v0, v1 = e0.get(group, {}).get(key), e1.get(group, {}).get(key)
                if v0 is None:
                    continue
                checked += 1
                ok = v1 is not None and sign * (v0 - v1) <= tol + 1e-9
                line = f"{'ok  ' if ok else 'FAIL'} [{name}] {key:<16} {v0} -> {v1} (allowed loss {tol})"
                lines.append(line)
                if not ok:
                    bad.append(line)
    if not checked:
        raise ValueError("the baseline has nothing to check")
    return lines, bad


def cmd_gate(a):
    try:
        docs = []
        for p in (a.baseline, a.run):
            with open(p) as f:
                docs.append(json.load(f))
        lines, bad = gate_check(*docs)
    except (OSError, ValueError, KeyError, TypeError) as e:
        print(f"gate: cannot compare: {e}", file=sys.stderr)
        return 2
    print("\n".join(lines))
    print(f"gate: {len(bad)} regression(s)" if bad else "gate: passed")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("prepare", help="build an evaluation set")
    p.add_argument("source", choices=["vocadito", "session"])
    p.add_argument("path")
    p.add_argument("--name")

    def common(p):
        p.add_argument("--set", action="append", help="set name (repeatable; default: all)")
        p.add_argument("--split", choices=["tune", "check", "all"], default="all")
        p.add_argument("-p", "--param", action="append", help="engine parameter name=value")
        p.add_argument("--wav2mid")
        p.add_argument("-j", "--jobs", type=int, default=os.cpu_count() or 4)
        p.add_argument("--out")

    p = sub.add_parser("run", help="score one configuration")
    common(p)
    p.add_argument("--per-file", action="store_true")
    p = sub.add_parser("sweep", help="grid search over parameters")
    common(p)
    p.set_defaults(split="tune")
    p.add_argument("-g", "--grid", action="append", help="name=v1,v2,...")
    p.add_argument("--top", type=int, default=3)
    p = sub.add_parser("compare", help="compare two saved runs")
    p.add_argument("a")
    p.add_argument("b")

    p = sub.add_parser("gate", help="fail (exit 1) if a run is worse than a baseline; exit 2 if not comparable")
    p.add_argument("baseline")
    p.add_argument("run")

    a = ap.parse_args()
    if a.cmd == "gate":
        sys.exit(cmd_gate(a))
    elif a.cmd == "prepare":
        (prepare_vocadito if a.source == "vocadito" else prepare_session)(a.path, **({"name": a.name} if a.source == "session" else {}))
    elif a.cmd == "run":
        cmd_run(a)
    elif a.cmd == "sweep":
        cmd_sweep(a)
    else:
        cmd_compare(a)


if __name__ == "__main__":
    main()
