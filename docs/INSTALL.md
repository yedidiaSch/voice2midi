# Installing

Download the file for your system and `SHA256SUMS.txt` from the release page.
File names are `voice2midi-<version>-<system>`.

**All builds are unsigned** (and not notarised on macOS). Your system cannot
check who made them, so it warns you. The checksum shows that the download is
the file on the release page, not who built it. If in doubt, build from source
(`docs/BUILD.md` in the repository).

```bash
sha256sum --ignore-missing -c SHA256SUMS.txt     # Linux
shasum -a 256 <file>                             # macOS: compare by eye
certutil -hashfile <file> SHA256                 # Windows: compare by eye
```

Close your DAW before installing or uninstalling, then rescan plugins.

## Windows (x64)

Run `voice2midi-<version>-windows-x64-setup.exe`. It needs administrator rights
and lets you choose the VST3 plugin, the standalone app or both.

Warnings: the browser may say the file "isn't commonly downloaded" (choose
*Keep*). SmartScreen shows "Windows protected your PC": click **More info**,
then **Run anyway**. The administrator prompt says **Unknown publisher**.
Antivirus software may also flag unsigned installers.

| Installed | Location |
|---|---|
| VST3 | `C:\Program Files\Common Files\VST3\Voice2Midi.vst3` |
| Standalone, licence | `C:\Program Files\Voice2Midi\` |

Uninstall: *Settings > Apps > Installed apps > Voice2Midi > Uninstall*.

## macOS (11 or newer, Apple silicon and Intel)

Open the `.pkg`. macOS refuses the first time ("Apple could not verify..." or
"unidentified developer"). On macOS 15 or newer: open *System Settings >
Privacy & Security*, scroll down and click **Open Anyway**, then confirm. On
older versions: right-click the file and choose **Open**.

| Installed | Location |
|---|---|
| VST3 | `/Library/Audio/Plug-Ins/VST3/Voice2Midi.vst3` |
| Audio Unit | `/Library/Audio/Plug-Ins/Components/Voice2Midi.component` |
| Standalone | `/Applications/Voice2Midi.app` |
| Licence, this file | `/Library/Application Support/Voice2Midi/` |

If the app or plugin is still reported as damaged or is not loaded by your DAW,
remove the quarantine flag from the installed copies, for example:

```bash
sudo xattr -dr com.apple.quarantine /Library/Audio/Plug-Ins/VST3/Voice2Midi.vst3
```

The standalone app asks for microphone access on first use.

Uninstall (macOS has no uninstaller for packages):

```bash
sudo rm -rf "/Library/Audio/Plug-Ins/VST3/Voice2Midi.vst3" \
  "/Library/Audio/Plug-Ins/Components/Voice2Midi.component" \
  "/Applications/Voice2Midi.app" "/Library/Application Support/Voice2Midi"
for part in vst3 au app docs; do sudo pkgutil --forget com.tonedetector.voice2midi.$part.pkg; done
```

## Linux (x86_64)

Built on Ubuntu 24.04: it needs a distribution at least that new (glibc 2.39),
plus ALSA, FreeType, Fontconfig and X11 libraries. No signature warnings appear.

```bash
tar -xzf voice2midi-<version>-linux-x86_64.tar.gz
cd voice2midi-<version>-linux-x86_64
./install.sh
```

This installs for the current user: the VST3 to `~/.vst3`, the standalone app to
`~/.local/bin` and the licence to `~/.local/share/voice2midi`. Uninstall with
`./install.sh --uninstall` from the same folder.

## Licence

Voice2Midi is free software under the GNU Affero General Public License v3.0.
The `LICENSE` file is in every package; the source is in the repository the
release came from.
