#!/usr/bin/env bash
# Installs the built package, checks the files and uninstalls it again.
# FOR CI RUNNERS: on Windows and macOS it installs system-wide.
#   bash packaging/test_package.sh <build-dir>
set -euo pipefail
build="$(cd "$1" && pwd)"
# shellcheck disable=SC1091
. "$build/product.env"

present() { for f in "$@"; do [ -e "$f" ] || { echo "missing: $f" >&2; exit 1; }; done; }
absent()  { for f in "$@"; do [ ! -e "$f" ] || { echo "still there: $f" >&2; exit 1; }; done; }

case "$(uname -s)" in
  Linux)
    tmp="$(mktemp -d)"
    tar -xzf "$build"/packages/*.tar.gz -C "$tmp"
    dir="$(echo "$tmp"/*)"
    present "$dir/LICENSE" "$dir/INSTALL.md"
    mkdir "$tmp/home"
    HOME="$tmp/home" "$dir/install.sh"
    installed=("$tmp/home/.vst3/$PRODUCT_NAME.vst3" "$tmp/home/.local/bin/$PRODUCT_NAME"
               "$tmp/home/.local/share/$FILE_STEM/LICENSE")
    present "${installed[@]}"
    HOME="$tmp/home" "$dir/install.sh" --uninstall
    absent "${installed[@]}"
    ;;
  Darwin)
    installed=("/Library/Audio/Plug-Ins/VST3/$PRODUCT_NAME.vst3"
               "/Library/Audio/Plug-Ins/Components/$PRODUCT_NAME.component"
               "/Applications/$PRODUCT_NAME.app"
               "/Library/Application Support/$PRODUCT_NAME")
    absent "${installed[@]}"
    sudo installer -pkg "$build"/packages/*.pkg -target /
    present "${installed[@]}" "/Library/Application Support/$PRODUCT_NAME/LICENSE"
    sudo rm -rf "${installed[@]}"
    ;;
  MINGW*|MSYS*)
    export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' # keep /VERYSILENT an option
    app="/c/Program Files/$PRODUCT_NAME"
    vst3="/c/Program Files/Common Files/VST3/$PRODUCT_NAME.vst3"
    "$build"/packages/*-setup.exe /VERYSILENT /SUPPRESSMSGBOXES /NORESTART
    present "$app/$PRODUCT_NAME.exe" "$app/LICENSE" "$vst3/Contents/x86_64-win/$PRODUCT_NAME.vst3"
    "$app/unins000.exe" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART
    # The uninstaller hands over to a temporary copy and returns early.
    for _ in $(seq 60); do [ -e "$app" ] || break; sleep 1; done
    absent "$app/$PRODUCT_NAME.exe" "$vst3/Contents/x86_64-win/$PRODUCT_NAME.vst3"
    ;;
  *)
    echo "unsupported system" >&2
    exit 1
    ;;
esac
echo "package test passed"
