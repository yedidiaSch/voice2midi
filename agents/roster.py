"""Who the agents are, which files each may change, and the hard limits."""
MODEL = "claude-sonnet-5-6"

MAX_RUNS_PER_APPROVAL = 2      # runs per agent, then stop and report. Not a CLI option.
MAX_PARALLEL = 3
RUN_TIMEOUT_S = 25 * 60        # one agent run
BATCH_TIMEOUT_S = 3 * 60 * 60  # no new run starts after this
RUN_BUDGET_USD = 2.5           # passed to claude --max-budget-usd
BATCH_BUDGET_USD = 25.0        # no new run starts if it could pass this
MAX_MESSAGES_PER_RUN = 6
MAX_MESSAGE_CHARS = 1500

MANAGER = "manager"
QA = "qa"

# Files several agents may need to touch. Merge conflicts are handled by crew.py.
ENGINE_SHARED = ["CMakeLists.txt", "src/engine/*", "src/app/wav2mid.cpp", "src/app/live.cpp"]

AGENTS = {
    "metrics": dict(
        after=[], owns=["tools/v2m_eval.py", "docs/EVALUATION.md", "tests/test_v2m_eval.py"],
        task="""Add an expression-fidelity metric to tools/v2m_eval.py: does the MIDI output (note number
plus pitch bend) follow the sung f0 curve? vocadito has f0 annotations in
eval-data/vocadito-raw/Annotations/F0/ (time_s, Hz, 0 = unvoiced). wav2mid already writes a .mid file with
the bend events; parse it with the standard library. Report median and p90 absolute error in cents and the
share of voiced time covered by a sounding note. Then add a `gate` subcommand that compares a run with a
saved baseline and exits non-zero on a regression, for use in CI. Unit-test the parser and the metric with
the standard unittest module. Tell `platform` how to call the gate."""),
    "dsp": dict(
        after=["metrics"], owns=["src/dsp/*", "tests/test_dsp.cpp", *ENGINE_SHARED],
        task="""Make the pitch front end cheaper so a smaller hop becomes possible. Replace the O(W*tau_max)
YIN difference loop in src/dsp/yin.cpp with an FFT-based one (src/dsp/fft.hpp exists), numerically
equivalent within a tight tolerance that you test against the direct loop. No allocation outside prepare().
Measure the time per hop before and after with a small benchmark test. Accuracy must not change."""),
    "segmentation": dict(
        after=["metrics"], owns=["src/midi/note_segmenter.*", "src/midi/expression_mapper.*",
                                 "tests/test_segmentation.cpp", *ENGINE_SHARED],
        task="""Studio mode: a held note with vibrato must stay one note. On the owner's own recording a
single vibrato note still becomes 8 notes (`score` shows it as vibrato 8/1); the pitch swings about +-0.8
semitone at 5-6 Hz around a centre 40 cents above F#, so it crosses the semitone boundary. The auto-tune
reference did not help. Build a real vibrato detector (periodic 4-8 Hz oscillation of the pitch, from past
frames plus the lookahead) and, while it is active, decide notes on the oscillation centre, not on the
instantaneous pitch. Real steps must still open notes. Strictness 1 may keep splitting; strictness 0.5 and
below should not. Also: scoops of 1-3 semitones over 150 ms should give one note, with bend carrying the
scoop. Judge by the vibrato count, split rate, missed rate and pitch fidelity together."""),
    "live": dict(
        after=["segmentation", "dsp"], owns=["src/midi/live_segmenter.*", "tests/test_live.cpp", *ENGINE_SHARED],
        task="""Live mode (src/midi/live_segmenter, src/engine/live_analyzer) works but needs two things.
(1) Bug first: calling prepare() or reset() twice during a note still leaves the note stuck, in Studio and
Live (tests/test_qa.cpp has it as a known defect). No sequence of prepare/reset/process may lose a note-off.
(2) Spurious notes: on real singing Live makes 5-10 per minute against about 2 in Studio. Find out what they
are (breath, consonants, note tails, octave errors) and suppress them without delaying clean attacks: the
attack-to-note-on delay should stay about where it is (at most 30 ms). Blips may start at low velocity and
pressure. Score with params live=1. Pitch fidelity in cents matters more here than the note number."""),
    "plugin": dict(
        after=[], owns=["src/plugin/*", "src/ui/*", "tools/editor_snapshot.cpp", "CMakeLists.txt"],
        task="""The new editor has never been seen. (1) Add tools/editor_snapshot.cpp and a CMake target named
editor_snapshot, built only with the plugin, that creates the processor and editor off screen (no display, no
audio device), feeds it a short synthetic sung phrase, and writes PNG files of the editor at its default and
minimum size and of every tab into the folder given as argument. Use the `snapshot` tool, look at the images
with Read, and fix what looks wrong: overlaps, cut-off text, contrast, alignment. (2) Expose the engine's
Live mode (Settings::live) as a clear Studio / Live switch: a new automatable parameter, default Studio, old
saved sessions must load as Studio, the reported latency must update, and processBlock stays free of locks
and allocation."""),
    "platform": dict(
        after=["metrics"], owns=[".github/*", "cmake/*", "packaging/*", "docs/BUILD.md", "CMakeLists.txt"],
        task="""Add GitHub Actions CI: build core and tests on Linux, Windows and macOS, build the plugin (VST3,
plus AU on macOS), run ctest, run pluginval on the plugin, and upload artifacts. Pin third-party actions to a
commit SHA only if you are certain of it, otherwise to a major version tag. Workflow permissions: contents
read. No secrets, no signing yet. Fix what blocks MSVC and Apple Clang in CMakeLists.txt (compiler flags).
You cannot run CI here, so say clearly what is untested."""),
    QA: dict(
        after=[], owns=["tests/*", "CMakeLists.txt"],
        task="""You are the test agent. You run last in each round, on the integrated result of everybody's
accepted work. Try to break it: read the diff of each agent's area, write tests for edge cases and claims
that are not proven (sample rates 44.1/48/96 kHz, block sizes, silence, clipping, extreme settings, long
notes). Do not weaken or delete existing checks. Give one verdict per agent that delivered work, backed by a
test or a tool result, and send each agent the concrete defect to fix."""),
}


def validate():
    """Refuse a roster whose dependencies are unknown or circular."""
    state = {}

    def visit(a, path):
        if state.get(a) == 2:
            return
        if state.get(a) == 1:
            raise ValueError("dependency cycle: " + " -> ".join(path + [a]))
        state[a] = 1
        for d in AGENTS[a]["after"]:
            if d not in AGENTS or d == QA:
                raise ValueError(f"{a} depends on {d!r}, which is not a worker")
            visit(d, path + [a])
        state[a] = 2

    for a in AGENTS:
        visit(a, [])
