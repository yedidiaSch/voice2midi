# Voice2Midi: Architecture

Voice2Midi is a VST3 plugin and standalone app. It converts one monophonic,
expressive source (a singing voice, clarinet, sax, flute or violin) into MIDI
that carries the full expression: notes, velocity, continuous pitch (vibrato,
slides, intonation), dynamics and timbre.

**Target:** studio use on Linux first, with C++20 and JUCE 8.
**Key decision:** latency is acceptable. The plugin looks ahead and reports its
latency to the host, and the host's delay compensation (PDC) lines the MIDI up
exactly with the audio. In the DAW the result has **zero effective latency**,
and every decision can use future audio.

---

## 1. Requirements

| # | Requirement |
|---|-------------|
| F1 | Monophonic pitch tracking, 40 Hz to 2 kHz; instrument presets narrow the range |
| F2 | Note segmentation: attacks (re-articulation), legato pitch changes, gaps and silence |
| F3 | Velocity from attack loudness |
| F4 | Continuous pitch as 14-bit pitch bend (vibrato, scoops, slides) |
| F5 | Continuous dynamics: MPE channel pressure in MPE mode, or CC11/CC2/CC7 in mono mode |
| F6 | Timbre (brightness, from the spectral centroid) as CC74 |
| F7 | Output modes: **MPE** (lower zone, per-note expression) and **Mono** (one channel, any synth) |
| F8 | Legato modes: **Retrigger** (a new note per pitch) and **Glide** (one note, pitch bend follows) |
| F9 | Parameters: A4, transpose, gate, onset sensitivity, velocity and dynamics ranges, bend range, minimum note length |
| F10 | Formats: VST3 and Standalone; the standalone sends MIDI to an output port |
| F11 | Offline tool `wav2mid`, which turns a WAV file into a MIDI file plus a feature CSV for evaluation |
| N1 | Audio thread: no allocation, locks or I/O; bounded time per block |
| N2 | Output is identical for any host block size |
| N3 | CPU: < 5% of one core at 48 kHz |
| N4 | Latency: fixed, reported to the host, about 100 ms |

---

## 2. Layers

```
┌───────────────────────────── JUCE (plugin/) ─────────────────────────────┐
│ Voice2MidiProcessor   processBlock → engine.process → juce::MidiBuffer    │
│                       audio pass-through delayed by L, parameter handling │
│ Voice2MidiEditor      note, pitch trace, level, parameters                │
└────────────────────────────────────┬─────────────────────────────────────┘
                                     │ plain C++ API, no JUCE types
┌────────────────────────────────────▼─────────────────────────────────────┐
│ engine/Voice2Midi   (facade, real-time safe)                              │
│   FeatureAnalyzer ─▶ NoteSegmenter (lookahead K) ─▶ ExpressionMapper ─▶ queue │
│   (YIN, FFT, level)   (notes + control curves)      (MPE / Mono bytes)    │
└──────────────────────────────────────────────────────────────────────────┘
        ▲ the same core is used by: wav2mid (offline), the tests and the tuner CLI
```

The core has **no JUCE dependency**. Everything musical is unit-tested and runs
offline on WAV files, which matters for quality work.

---

## 3. Signal flow and timing

```
input samples ──▶ FeatureAnalyzer ── one frame every hop H (≈2.7 ms) ──▶ NoteSegmenter
                  analysis span S, frame centered at c = newest − S/2      decides frame t
                                                                           when frame t+K exists
```
- **Hop** `H = round(fs · 128/48000)`, which is 128 samples at 48 kHz (2.67 ms timing resolution).
- **Analysis span** `S = max(W + τmax, Nfft)`. Each frame represents its center `c`, so the analysis delay is `S/2`.
- **Lookahead** `K` frames (default 80 ms). The decision for frame `t` uses frames `[t−P, t+K]`.
- **Reported latency** `L = S/2 + K·H`.

A decision about frame `t` is made exactly when the newest input sample is `c_t + L`.
The resulting MIDI event is stamped at output sample `c_t + L`, which always falls
inside the block being processed. After the host's delay compensation it lands
exactly at `c_t`. Because the engine hops internally and is independent of the
block size, any buffer size produces bit-identical output (N2).

---

## 4. Components

### 4.1 FeatureAnalyzer (per hop)
| Feature | Method |
|---------|--------|
| `f0`, `confidence`, `voiced` | YIN (threshold 0.15, parabolic interpolation). `W = 1.5·τmax`, and `τmax = fs/minHz` comes from the preset |
| `levelDb` | RMS over a 10 ms window centered on `c` |
| `centroidHz` | Hann window, real FFT (N = 1024 at 48 kHz), magnitude-weighted mean frequency |
| `flux` | Positive log-spectral flux (logged to the CSV; reserved for consonant-onset detection later) |

### 4.2 NoteSegmenter (lookahead state machine)
For each frame `t`, using frames `[t−P, t+K]`:
1. **Pitch:** a ±2-frame median of the voiced MIDI values. Because it looks both ways it doesn't lag, and it removes octave blips.
2. **Active:** `voiced && level > gate`. Inside a note the gate drops by 6 dB of hysteresis.
3. **Onset (attack):** a local maximum of the level slope, where the level over the next 10 ms rises above the minimum of the previous 30 ms by more than `riseDb(sensitivity)`.
4. **State machine:**

```
          active for ≥ minNote ahead                 no active frames within gap window ahead
  IDLE ─────────────────────────────▶ IN_NOTE ──────────────────────────────────────▶ IDLE
                                       │  ▲   (note off at t)
             onset & age ≥ minNote     │  │   legato: pitch over the next minNote
             → off + on (retrigger)    └──┘   settles on a new semitone (Retrigger mode)
                                              → on(new) then off(old) at the same time
```
5. **Note pitch at note-on:** the median pitch over `[t+20 ms, t+60 ms]`. Skipping the first 20 ms avoids the attack scoop, and this is the main reason lookahead improves quality.
6. **Velocity:** the peak level over `[t, t+30 ms]`, mapped linearly from `[velMinDb, velMaxDb]` to 1–127, with a curve parameter.
7. **While a note sounds:** `bend = pitch(t) − note` (held through unvoiced blips), `pressure = map(level)` with smoothing, and `timbre = map(log centroid)`.

The segmenter emits **abstract** events (`NoteOn`, `NoteOff`, `Bend`, `Pressure`,
`Timbre`), each with a sample timestamp. It knows nothing about MIDI channels.

### 4.3 ExpressionMapper (abstract events → MIDI 1.0 bytes)
| | MPE (default) | Mono |
|---|---|---|
| Channels | Lower zone: master ch 1, members 2–16, round-robin | One channel (default 1) |
| Setup message | MCM (RPN 6 = 15) on ch 1; RPN 0 (bend range) on each member | RPN 0 = bend range |
| Bend range | ±48 (MPE default) | ±2 by default (works with any synth) |
| Order at note-on | bend → CC74 → pressure → Note On (on the member channel) | bend → Note On |
| Dynamics | Channel pressure (per note) | CC11 by default (CC2/CC7 selectable) |
| Timbre | CC74 | CC74 |
| Legato | The new note starts on a new channel before the old one ends | On before off (mono synths read this as legato) |

Continuous messages are thinned so that one is sent only when the value changes
(bend ≥ 2 LSB, pressure and CC ≥ 1).

### 4.4 Voice2Midi (facade)
```cpp
void prepare(double sampleRate, const Settings&);  // allocates; may change latency
int  latencySamples() const;
void setRuntime(const RuntimeSettings&);           // real-time safe POD copy
void process(const float* in, int n, MidiSink&);   // real-time safe
Status status() const;                             // atomics, read by the UI
```
`Settings` holds the structural parameters (pitch range, lookahead), which
change buffer sizes and latency. Changing one makes the processor suspend
processing, call `prepare` again and call `setLatencySamples`. `RuntimeSettings`
holds everything else and can change on any block.

---

## 5. Plugin specifics
- **Buses:** stereo or mono input (downmixed to mono), stereo output. The audio passes through delayed by `L`, so it stays aligned after delay compensation.
- **VST3 flags:** `NEEDS_MIDI_OUTPUT`. It is not a synth and not a MIDI effect: it takes audio in and sends MIDI out. On Linux, Reaper and Bitwig route this natively.
- **Standalone:** JUCE's standalone holder plus a MIDI output selector (ALSA), so it can drive any synth or DAW through `aconnect` or a virtual port.
- **Editor:** a large note name, Hz and cents, an input meter, an "in note" indicator, a 5-second scrolling pitch trace with note bars, and the parameters.

---

## 6. Quality and testing
| Level | What |
|-------|------|
| Unit | YIN accuracy, note naming, ring buffer, FFT against a DFT |
| Segmentation | Synthetic phrases: separated notes, legato steps, vibrato (one note, oscillating bend), tongued repeats of one pitch, a slide in Glide mode, a loudness-to-velocity ordering check |
| MIDI | MPE: MCM present, channel rotation, on/off channels match, bend range RPN |
| Determinism | Block sizes 1, 64, 512 and 4096 produce identical event streams |
| Offline evaluation | `wav2mid` on real recordings, compared with hand-made reference MIDI. Planned metrics: onset F1 (±50 ms), pitch accuracy, false notes per minute |

---

## 7. Roadmap
1. **Now:** core engine, `wav2mid`, tests, VST3 and Standalone with a basic editor.
2. **Next:** tuning on real recordings of voice and clarinet; a breath and consonant onset detector using flux; preset system.
3. **Later:** an FFT-based YIN difference function; a pitch-bend scale option for non-MPE synths; MIDI 2.0 (per-note pitch, 32-bit); CLAP; Windows and macOS builds.
4. **Research:** a neural pitch model (CREPE or FCPE style) as a "quality" mode, since latency isn't a constraint.
