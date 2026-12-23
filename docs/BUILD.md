# Building and CI

Linux is the tested platform. The Windows and macOS builds have **not been run
yet**: the CI workflow and the MSVC / Apple Clang settings are untested there.

## Build

Needs CMake 3.22 or newer, a C++20 compiler and the JUCE submodule
(`git submodule update --init --depth 1`). Linux packages are listed in the
[README](../README.md#requirements).

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

`--config` and `-C` matter only for Visual Studio and Xcode.

| Option | Default | Meaning |
|---|---|---|
| `V2M_BUILD_PLUGIN` | ON | Build VST3, Standalone and (macOS) AU |
| `V2M_BUILD_TOOLS` | ON | Build `wav2mid`, `tone_detector`, and `v2m_live` (ALSA) |
| `V2M_COPY_PLUGIN` | ON, OFF on Windows | Install the plugin into the user's plugin folder after building |

On Windows and macOS `tone_detector` has no microphone input (`--wav` and
`--sine` only) and `v2m_live` is not built.

For a universal macOS build add
`"-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0`.

## CI (`.github/workflows/ci.yml`)

Runs on pushes to `main`, on pull requests and by hand.

- **linux, windows, macos:** build, `ctest`, `pluginval` (strictness 5) on the
  VST3 and on macOS the AU, then upload the binaries. Linux also runs the Python
  tests.
- **accuracy gate** (pull requests): builds `wav2mid` from the base and from the
  PR, scores both on vocadito with the PR's `tools/v2m_eval.py`, and fails on a
  loss of pitch fidelity, dynamics correlation or note accuracy beyond the limits
  in `GATE_RULES`. See [EVALUATION.md](EVALUATION.md).

The workflow has read-only permissions and uses no secrets. Binaries are **not
signed or notarised**, so macOS Gatekeeper and Windows SmartScreen will warn.

Actions are pinned to major version tags. The `pluginval` release and the
vocadito archive are downloaded without a checksum.
