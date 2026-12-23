# Building and CI

CI builds Linux, Windows and macOS. Installing a release is covered in
[INSTALL.md](INSTALL.md).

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

## Packages

After a build with the plugin:

```bash
cmake -DCONFIG=Release -P build/package.cmake    # result in build/packages/
```

This makes a `.tar.gz` on Linux, a `.pkg` on macOS (needs a build with all of
VST3, AU and Standalone) and an Inno Setup installer on Windows (needs Inno
Setup 6). **All are unsigned.** Signing belongs in `v2m_sign()` in
`cmake/package.cmake.in`, the one place marked `SIGNING GOES HERE`.

The product name, company, bundle ID and plugin codes are set at the top of
`CMakeLists.txt`, the version in `project()`. The package scripts and workflows
read them from there. `docs/INSTALL.md`, the README and some source strings
spell the name out and need editing on a rename.

`packaging/test_package.sh build` installs, checks and uninstalls the package.
It is meant for CI: on Windows and macOS it installs system-wide.

## Releases (`.github/workflows/release.yml`)

Set the version in `project()`, then push a tag `v<version>` (or
`v<version>-rc1`, marked as a pre-release). The workflow runs all of `ci.yml`,
writes `SHA256SUMS.txt` and creates a **draft** release; publish it by hand.
Only the publishing job can write to the repository.

## CI (`.github/workflows/ci.yml`)

Runs on pushes to `main`, on pull requests and by hand.

- **linux, windows, macos:** build, `ctest`, `pluginval` (strictness 5) on the
  VST3 and on macOS the AU, then build the package, install and uninstall it,
  and upload it. Linux also runs the Python tests.
- **accuracy gate** (pull requests): builds `wav2mid` from the base and from the
  PR, scores both on vocadito with the PR's `tools/v2m_eval.py`, and fails on a
  loss of pitch fidelity, dynamics correlation or note accuracy beyond the limits
  in `GATE_RULES`. See [EVALUATION.md](EVALUATION.md).

The workflow has read-only permissions and uses no secrets.

Actions are pinned to major version tags. The `pluginval` release and the
vocadito archive are downloaded without a checksum.
