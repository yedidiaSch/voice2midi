# Voice2Midi

**Voice2Midi turns a single voice or instrument into expressive MIDI: notes, velocity, vibrato, slides, dynamics and timbre.**

It is a VST3 plugin and a standalone app, written in C++20 with JUCE 8. Feed it a
singer, a clarinet, a sax or any other monophonic source, and it plays your
synths with the phrasing of the original performance, not just the note
numbers.

![Voice2Midi standalone](docs/images/screenshot.png)

---

## Features

- **Full expression:** every musical aspect of the performance has its own MIDI stream.

  | Performance | MIDI |
  |---|---|
  | Note starts, re-attacks, legato changes | Note On / Off |
  | Attack strength | Velocity |
  | Vibrato, scoops, slides, intonation | 14-bit pitch bend |
  | Swells and fades within a note | MPE pressure, or CC11 / CC2 / CC7 |
  | Brightness (spectral centroid) | CC74 |

- **MPE output (default):** each note gets its own channel and its own expression. Works with Vital, Surge XT, Pigments, Equator and other MPE synths.
- **Mono output:** one channel with pitch bend and CCs, for any synth.
- **Studio-grade timing:**
  - The plugin looks about 80 ms ahead before deciding each note.
  - It reports its fixed latency to the host. The DAW's delay compensation then places the MIDI exactly on the audio, so in the DAW the result has zero effective latency.
- **Sample-accurate and deterministic:** the output is identical for any host buffer size.
- **Musical decisions:**
  - Note pitch comes from after the attack scoop.
  - Isolated octave errors are filtered out.
  - Short unvoiced gaps are bridged.
  - Legato and tongued repeats are detected.
- **Legato modes:** *Retrigger* plays a new note for each pitch; *Glide* keeps one note and follows the pitch with bend.
- **Instrument presets:** Voice, Clarinet, Sax / Low voice, Flute / High and Wide.
- **Real-time safe engine:** no allocations, locks or I/O on the audio thread.

---

## How it works

```
audio in ─▶ FeatureAnalyzer ───────────▶ NoteSegmenter ─────────────▶ ExpressionMapper ─▶ MIDI out
            every 2.7 ms:                 lookahead state machine:       MPE / Mono
            • pitch (YIN)                 • note on / off                • channel allocation
            • level (10 ms RMS)           • re-attack and legato         • MCM / RPN setup
            • spectral centroid           • velocity, bend,              • message thinning
                                            pressure, timbre
```

The detection core (`src/`) is plain C++ with **no JUCE dependency**. The same
engine runs in the plugin, in the offline `wav2mid` converter and in the unit
tests. The full design, including timing math, the segmentation rules and the
real-time rules, is in **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)**.

---

## Getting started

### Requirements
- Linux (tested on Ubuntu 24.04). Windows and macOS are on the roadmap.
- CMake ≥ 3.22 and a C++20 compiler (GCC 13 or newer, or Clang 16 or newer).
- JUCE's Linux dependencies:

```bash
sudo apt install build-essential cmake pkg-config libasound2-dev libfreetype-dev \
     libfontconfig1-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev \
     libxcomposite-dev libxext-dev libgl-dev
```

### Build
```bash
git clone --recursive git@github.com:yedidiaSch/voice2midi.git
cd voice2midi
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

If you cloned without `--recursive`, run `git submodule update --init --depth 1`.
To build only the core, tools and tests (no JUCE), add `-DV2M_BUILD_PLUGIN=OFF`.

| Output | Location |
|---|---|
| VST3 plugin | `build/Voice2Midi_artefacts/Release/VST3/Voice2Midi.vst3` (also installed to `~/.vst3`) |
| Standalone app | `build/Voice2Midi_artefacts/Release/Standalone/Voice2Midi` |
| Offline converter | `build/wav2mid` |
| Live MIDI bridge | `build/v2m_live` |
| Terminal tuner | `build/tone_detector` |

---

## Usage

### In a DAW (VST3)
1. Insert **Voice2Midi** on the audio track that holds the voice or instrument.
2. Route the plugin's **MIDI output** to a synth track:
   - **Reaper:** add a send from the audio track to the synth track, with *MIDI* enabled and *audio* off.
   - **Bitwig:** set the synth track's input to the Voice2Midi track's note output.
3. Pick an **Instrument** preset and an **Output Mode**:
   - **MPE:** enable MPE on the synth. The bend range defaults to ±48.
   - **Mono:** set the synth's pitch-bend range to match **Mono Bend Range** (default ±2).

The audio passes through, delayed by the same amount the plugin reports, so it
stays in sync.

### Standalone
1. Launch the app.
2. Click the yellow banner to unmute the input. Pass-through is off by default in the standalone, so this is safe.
3. In **Options → Audio/MIDI Settings**, choose the input device and a **MIDI output**.
4. Connect that port to a synth, using `aconnect` or the PipeWire or JACK patchbay.

### Live: sing into a synth (`v2m_live`)
`v2m_live` runs the engine on the microphone in real time and publishes an ALSA
MIDI port named **Voice2Midi**, so any ALSA or RtMidi synth can be played by
voice.

```bash
./build/v2m_live                       # mic -> MIDI port "Voice2Midi" (Mono, bend ±1, loudness -> CC7)
./build/v2m_live --demo                # built-in test phrase instead of the mic
./build/v2m_live --mpe --lookahead 30  # MPE output, less delay
```

`tools/sing_to_synth.sh` is an end-to-end harness for the companion
[synthUI / Mirage](https://github.com/yedidiaSch/Mirage) project. It builds everything,
starts the bridge, launches the synth, verifies the MIDI link and reports
PASS or FAIL:

```bash
tools/sing_to_synth.sh demo     # automated test: demo phrase -> synth (you hear it), PASS/FAIL
tools/sing_to_synth.sh live     # put on earphones and sing; Ctrl+C to stop
tools/sing_to_synth.sh wav take.wav
```

In live mode the delay from voice to synth is about 60 ms of engine
lookahead, plus audio buffering. Use `--lookahead 30` to reduce it, at some
cost to accuracy.

### Offline: `wav2mid`
```bash
./build/wav2mid take.wav take.mid --preset 1 --mode mpe
```
```
start(s)  note   vel   dur(ms)
0.105     G4     91    426
0.531     G4     91    379
...
```
`wav2mid` writes a MIDI file aligned with the audio. Add `--csv features.csv` to
dump per-frame pitch, level and centroid for analysis. Run `wav2mid` with no
arguments to see all options.

---

## Parameters

| Parameter | Default | Description |
|---|---|---|
| Instrument | Voice | Pitch-range preset. Also sets the analysis window (changes latency) |
| Output Mode | MPE | `MPE` (lower zone, channels 2–16) or `Mono` |
| Legato | Retrigger | `Retrigger`: a new note for each pitch. `Glide`: one note plus pitch bend |
| A4 Reference | 440 Hz | Tuning reference, 415–466 Hz |
| Transpose | 0 | Output transpose in semitones (±36) |
| Gate | −50 dB | Input level below this counts as silence |
| Onset Sensitivity | 0.50 | How easily a re-attack starts a new note |
| Min Note Length | 60 ms | Shorter events are ignored |
| Gap Bridging | 40 ms | Unvoiced gaps shorter than this keep the note alive |
| Velocity Floor / Ceiling / Curve | −40 / −6 dB / 1.0 | Attack level → velocity mapping |
| Dynamics Floor / Ceiling | −50 / −6 dB | Level → pressure / CC mapping |
| Mono Dynamics To | CC11 | CC11, CC2, CC7, CC1 or Channel Pressure (Mono mode) |
| MPE / Mono Bend Range | 48 / 2 | Pitch-bend range in semitones |
| Send Pitch Bend / Dynamics / Timbre | on | Turn each expression stream on or off |
| Lookahead | 80 ms | Decision horizon. Longer is more accurate and adds latency |
| Pass Audio Through | on (plugin), off (standalone) | Monitor the input, latency-aligned |

---

## Project layout

```
src/
  core/      note naming, lock-free SPSC ring buffer
  dsp/       YIN pitch detector, FFT, FeatureAnalyzer
  midi/      NoteSegmenter, ExpressionMapper (MPE/Mono), SMF writer
  engine/    Voice2Midi facade + settings (real-time safe)
  plugin/    JUCE AudioProcessor + editor (pitch trace, meter)
  audio/     ALSA / WAV / test-signal sources (CLI tools)
  app/       wav2mid, v2m_live (mic -> ALSA MIDI port), terminal tuner
tools/       sing_to_synth.sh end-to-end harness (Voice2Midi -> synthUI)
tests/       unit tests and synthetic musical-phrase tests
docs/        architecture and design notes
third_party/ JUCE (git submodule, pinned to 8.0.15)
```

---

## Testing

`ctest` runs two suites:
- **core_tests:**
  - note naming and transposition
  - YIN accuracy within ±3 cents from 55 Hz to 1.76 kHz, for pure and harmonic-rich tones
  - noise and silence rejection
  - a ring-buffer stress test
- **v2m_tests:** synthetic phrases:
  - separate notes, checked for onset and offset timing
  - legato steps
  - vibrato, checked for its bend range
  - tongued repeats
  - velocity ordering
  - Glide mode
  - MPE and Mono message structure
  - identical output for block sizes from 1 to 4096

---

## Roadmap

- [ ] Tune the settings on real vocal and clarinet recordings, with an offline scoring harness
- [ ] Breath and consonant onset detection (spectral flux)
- [ ] Custom editor UI and a user preset system
- [ ] FFT-based YIN difference function (lower CPU)
- [ ] MIDI 2.0 output and the CLAP format
- [ ] Windows and macOS builds
- [ ] Optional neural pitch model for a "quality" mode

---

## License

This is a private project and no license has been chosen yet. All rights reserved.
JUCE is used under its own license terms; see `third_party/JUCE/LICENSE.md`.
