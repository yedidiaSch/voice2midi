#!/usr/bin/env python3
"""Closed-loop check: analyse a synth's recorded output with wav2mid and compare it
with the notes Voice2Midi sent for the built-in demo phrase.

usage: verify_render.py WAV2MID RECORDING.wav
exit 0 = PASS, 1 = FAIL
"""
import csv
import os
import subprocess
import sys
import tempfile

# Demo phrase as Voice2Midi renders it (see DemoSource in src/app/live.cpp):
# arpeggio | legato scale down | long vibrato A4 | 4x tongued G4 | quick slide D4 -> G4
# (a 300 ms slide is a glide into the new note: no passing semitones)
EXPECTED = [60, 64, 67, 72,
            72, 71, 69, 67, 65, 64, 62, 60,
            69,
            67, 67, 67, 67,
            62, 67]
NAMES = {"C": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3, "E": 4, "F": 5, "F#": 6, "Gb": 6,
         "G": 7, "G#": 8, "Ab": 8, "A": 9, "A#": 10, "Bb": 10, "B": 11}


def name_to_midi(n):
    i = len(n) - 1
    while i > 0 and (n[i].isdigit() or n[i] == "-"):
        i -= 1
    return NAMES[n[: i + 1]] + 12 * (int(n[i + 1:]) + 1)


def lcs(a, b):
    t = [[0] * (len(b) + 1) for _ in range(len(a) + 1)]
    for i, x in enumerate(a):
        for j, y in enumerate(b):
            t[i + 1][j + 1] = t[i][j] + 1 if x == y else max(t[i][j + 1], t[i + 1][j])
    return t[-1][-1]


def main():
    wav2mid, rec = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory() as d:
        csv_path = os.path.join(d, "f.csv")
        out = subprocess.run([wav2mid, rec, os.path.join(d, "r.mid"), "--preset", "4", "--csv", csv_path],
                             capture_output=True, text=True, check=True).stdout
        notes = []
        for line in out.splitlines()[1:]:
            parts = line.split()
            if len(parts) == 4 and parts[0][0].isdigit():
                notes.append((float(parts[0]), name_to_midi(parts[1]), float(parts[3])))
        frames = [r for r in csv.DictReader(open(csv_path)) if int(r["voiced"])]

    got = [n for _, n, _ in notes]
    match = lcs(EXPECTED, got)
    print(f"  synth played {len(got)} notes, {match}/{len(EXPECTED)} match the phrase in order")
    print("  heard:", " ".join(str(n) for n in got))

    ok = True
    if match < len(EXPECTED) - 1 or len(got) > len(EXPECTED) + 2:
        print("  FAIL: note sequence differs from what was sent")
        ok = False

    # Vibrato: longest note, last 60% of it, pitch excursion (sent: +-0.25 semitone).
    if notes:
        start, midi, dur = max(notes, key=lambda n: n[2])
        t0, t1 = start + 0.4 * dur / 1000, start + dur / 1000 - 0.05
        seg = [float(r["midi"]) for r in frames if t0 < float(r["time_s"]) < t1]
        if seg:
            depth = (max(seg) - min(seg)) / 2
            centre = (max(seg) + min(seg)) / 2
            print(f"  vibrato on the long note: +-{depth:.2f} semitones around {centre:.2f} (sent +-0.25 around 69)")
            if not (0.12 < depth < 0.45 and abs(centre - 69) < 0.2):
                print("  FAIL: pitch bend is not rendered correctly (check the synth's bend range / MPE mode)")
                ok = False
    # Stability: pitch wobble inside the 4 detached arpeggio notes, which are sent with no bend
    # (anything here comes from the synth: random detune, drift LFO, unstable oscillators).
    wobble = []
    for start, midi, dur in notes[:4]:
        t0, t1 = start + 0.25 * dur / 1000, start + 0.75 * dur / 1000
        seg = [float(r["midi"]) for r in frames if t0 < float(r["time_s"]) < t1]
        if len(seg) > 10:
            mean = sum(seg) / len(seg)
            wobble.append(((sum((x - mean) ** 2 for x in seg) / len(seg)) ** 0.5 * 100, (mean - midi) * 100))
    if wobble:
        jitter = sum(w for w, _ in wobble) / len(wobble)
        offset = max(abs(o) for _, o in wobble)
        print(f"  steady notes: pitch wobble {jitter:.1f} cents RMS, worst tuning offset {offset:.1f} cents")
    print("  closed-loop:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
