# Evaluation on real singing

`tools/v2m_eval.py` runs the offline engine (`wav2mid --notes`) on labelled
recordings, compares its notes with reference notes, and sweeps engine
parameters. It uses the Python standard library only.

## Data

Everything lives in `eval-data/`, which is not in git.

| Set | What | Labels | Use |
|---|---|---|---|
| `vocadito` | 40 solo a cappella excerpts, 29 singers, 7 languages ([Zenodo 5578807](https://zenodo.org/records/5578807), CC BY 4.0) | Note onset, offset and pitch from two annotators | Main score |
| `my-voice-YYYY-MM-DD` | One `tools/vocal_test.py` session: sustain, staccato, scale, vibrato, crescendo, dynamics | Expected note count per exercise | Sanity check on my own voice |

Get vocadito:

```bash
mkdir -p eval-data/downloads && cd eval-data/downloads
curl -L -o vocadito.zip https://zenodo.org/api/records/5578807/files/vocadito.zip/content
mkdir -p ../vocadito-raw && cd ../vocadito-raw && unzip ../downloads/vocadito.zip && rm -rf __MACOSX
cd ../.. && tools/v2m_eval.py prepare vocadito eval-data/vocadito-raw
```

Add a vocal-test session:

```bash
tools/v2m_eval.py prepare session build/vocal-test/<timestamp> --name my-voice-<date>
```

Raw mic takes are usually far below the engine's gate. `prepare session` applies
one gain to the whole session (peak to -6 dBFS, at most +50 dB), and sets the gate
from the room noise in the "silence" exercise (95th percentile + 8 dB, between
-60 and -30 dB). This is the same idea as the auto-level in `tools/vocal_test.py`.

## Splits

vocadito is split by singer, so no singer is in both halves: `tune` (25 tracks)
for sweeps, `check` (15 tracks) to confirm a change. Session sets are in both.

## Metrics

Standard note-transcription matching, as in mir_eval: maximum bipartite matching,
onset within 50 ms, pitch within 50 cents, and for "with offset" the offset within
max(50 ms, 20% of the note).

| Metric | Meaning |
|---|---|
| F onset+pitch | Main score |
| F onset only | Segmentation quality, ignoring pitch |
| split rate | Share of reference notes with 2+ detected onsets inside them |
| missed rate | Share of reference notes with no detected onset inside |
| spurious/min | Detected notes that overlap no reference note |
| annotator agreement | Annotator 2 scored against annotator 1: a practical ceiling |

Offline runs apply latency compensation, so onset error measures timing
precision, not latency. Latency is reported separately. `-p live=1`
(`wav2mid --live`, where the build has it) has no compensation: its note times
include the real detection delay, so do not compare its onset error with offline
runs. `-p auto-tune=0|1` also needs a build that has the flag.

`by singer tuning` splits the note score by how far a file's reference pitches
sit from equal temperament (circular mean; off grid above 20 cents).

## Expression fidelity

Note scores say where notes start, not what you hear. These read the `.mid` file.

| Metric | Meaning |
|---|---|
| cents median / p90 | Absolute error between note + pitch bend (bend range from RPN 0) and the sung f0 (vocadito `Annotations/F0`), over voiced frames that have a sounding note |
| coverage | Share of voiced time with a sounding note. Read it with the cents: silence has no pitch error |
| pressure r (`dyn_corr`) | Correlation of channel pressure (CC11 in mono) with the audio level in dB over sounding frames; median over files |
| velocity r (`vel_corr`) | Correlation of note velocity with the peak level in the first 60 ms of the note; median over files with 5+ notes |

The level is the first channel's RMS in 30 ms windows every 10 ms. Correlation
shows that dynamics rise and fall with the voice, not that the range is right: a
compressed but proportional curve still scores high.

vocadito, defaults: median 5.99 cents, p90 27.55, coverage 96.6%, pressure r
0.905, velocity r 0.969. Strictness 1 gives almost the same pitch and dynamics
(p90 27.6, r 0.905 / 0.958) although it detects 47% more notes.

## Regression gate (CI)

```bash
tools/v2m_eval.py run --set vocadito --wav2mid BASE_BUILD/wav2mid --out base.json
tools/v2m_eval.py run --set vocadito --wav2mid NEW_BUILD/wav2mid --out new.json
tools/v2m_eval.py gate base.json new.json
```

Exit code 0: passed. 1: regression. 2: cannot compare (unreadable file, or a
different split or file list). Allowed loss against the baseline:

| Key | Allowed loss |
|---|---|
| cents median / p90 | 1 / 3 cents |
| coverage | 0.01 |
| pressure r / velocity r | 0.02 / 0.05 |
| F onset+pitch | 0.02 |
| count error (session sets) | 2 |

The tolerances are judgement calls (`GATE_RULES` in the script), not measured
noise. Unit tests: `python3 -m unittest tests/test_v2m_eval.py`.

## Results

2026-12-23, Voice preset, MPE, Retrigger, lookahead 80 ms (latency 98 ms).

| | Before | After | Annotators |
|---|---|---|---|
| vocadito F onset+pitch | 0.454 | **0.507** | 0.728 |
| precision / recall | 0.389 / 0.546 | 0.518 / 0.497 | |
| detected notes per reference note | 1.40 | 0.96 | |
| split rate | 38% | **15%** | |
| spurious notes per minute | 5.5 | 2.2 | |
| held-out singers (`check`) F | 0.407 | 0.457 | 0.705 |
| my voice: count error (7 exercises) | 47 | 15 | |
| my voice: vibrato (expect 1) | 28 | 8 | |

The change: Retrigger legato decisions used the median pitch of the next 60 ms
only. Vibrato swings across a semitone boundary within that window, and many
singers hold a note 30-40 cents off the equal-tempered grid. Now the median also
reaches 60 ms back inside the note (`kCenterPastMs`), and a step must pass the
boundary by 0.35 semitone instead of 0.15 (`kLegatoHysteresis`). A 100 ms window
kills more vibrato splits (my vibrato: 3 notes) but lowers F to 0.473.

Sensitivity, minimum note and gap barely move the score: the splits came from
legato decisions, not from onsets (Glide mode, which never retriggers on pitch,
has a 0.4% split rate).

## Note Strictness

The look-back window and the hysteresis are one setting, Note Strictness (0..1,
default 0.5). 0 favours expression: the voice's movement stays inside one note as
pitch bend. 1 is the old behaviour: a new note on every clear semitone step.

| Strictness | vocadito F | precision / recall | split rate | my voice: vibrato | my voice: count error |
|---|---|---|---|---|---|
| 0 (loose) | 0.442 | 0.490 / 0.403 | 6.9% | 2 | 8 |
| 0.25 | 0.480 | 0.517 / 0.448 | 9.4% | 3 | 10 |
| **0.5 (default)** | **0.507** | 0.518 / 0.497 | 14.6% | 8 | 15 |
| 0.75 | 0.495 | 0.466 / 0.527 | 25.2% | 19 | 32 |
| 1 (strict, old) | 0.454 | 0.388 / 0.547 | 38.8% | 28 | 47 |

Missing a quick note on the loose side is acceptable by design: the pitch bend
still carries what was sung, and a singer who is off pitch is heard as off pitch.

## What is still wrong

1. **Recall fell** (0.55 to 0.50) at the default strictness. Some real short
   steps are now missed; the strict end of the knob gets them back. A vibrato
   detector (4-7 Hz oscillation in the pitch) could use the wide window only
   during vibrato, and so raise recall without more splits.
2. **Tuning offset.** My voice sits about 40 cents sharp of the grid, right on the
   F#/G boundary. Setting A4 to 450 Hz cuts my vibrato to 1-5 notes. A per-singer
   reference that the engine learns from the first seconds of singing would fix
   this without a setting.
3. **Scoops at the attack.** Notes that slide in from above (dynamics exercise:
   45 to 42.5 over 200 ms) start on the wrong note and then retrigger.
4. **Offsets** are weak (F with offset 0.35 against 0.62 for the annotators).
5. **Count labels are weak.** Only 7 exercises of one session. More sessions, or
   my own takes with note labels, would make the "my voice" number trustworthy.
