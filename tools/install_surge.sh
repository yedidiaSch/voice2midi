#!/usr/bin/env bash
# Install Surge XT (free, open-source reference synth) for the current user - no sudo.
# Downloads the official .deb, verifies its MD5 against the release's md5sum.txt and
# extracts it to ~/.local/opt/surge-xt.  Safe to re-run (no-op when already installed).
set -euo pipefail
VERSION="${SURGE_VERSION:-1.3.4}"
DEST="${SURGE_DIR:-$HOME/.local/opt/surge-xt}"
DEB="surge-xt-linux-x64-${VERSION}.deb"
BASE="https://github.com/surge-synthesizer/releases-xt/releases/download/${VERSION}"

link_vst3() {  # make the VST3 visible to hosts (Reaper, Carla) without touching system dirs
  mkdir -p "$HOME/.vst3"
  ln -sfn "$DEST/usr/lib/vst3/Surge XT.vst3" "$HOME/.vst3/Surge XT.vst3"
}

if [[ -x "$DEST/usr/bin/surge-xt-cli" ]] && "$DEST/usr/bin/surge-xt-cli" --version 2>/dev/null | grep -q "$VERSION"; then
  link_vst3; echo "Surge XT $VERSION already installed in $DEST"; exit 0
fi

dl="$(mktemp -d)"; trap 'rm -rf "$dl"' EXIT
echo "Downloading Surge XT $VERSION..."
curl -fsSL -o "$dl/$DEB" "$BASE/$DEB"
curl -fsSL -o "$dl/md5sum.txt" "$BASE/md5sum.txt"
want=$(awk -v f="$DEB" '$2 ~ f"$" {print $1}' "$dl/md5sum.txt")
got=$(md5sum "$dl/$DEB" | awk '{print $1}')
[[ -n "$want" && "$want" == "$got" ]] || { echo "checksum mismatch ($got != $want)"; exit 1; }
echo "Checksum OK ($got)"

rm -rf "$DEST"; mkdir -p "$DEST"
dpkg-deb -x "$dl/$DEB" "$DEST"
missing=$(ldd "$DEST/usr/bin/Surge XT" "$DEST/usr/bin/surge-xt-cli" | grep "not found" || true)
[[ -z "$missing" ]] || { echo "missing system libraries:"; echo "$missing"; exit 1; }

link_vst3

echo "Installed Surge XT $VERSION:"
echo "  GUI : \"$DEST/usr/bin/Surge XT\""
echo "  CLI : $DEST/usr/bin/surge-xt-cli"
echo "  VST3: ~/.vst3/Surge XT.vst3"
