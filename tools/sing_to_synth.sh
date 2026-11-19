#!/usr/bin/env bash
# End-to-end: Voice2Midi -> synthUI. Sing into the mic, hear the synth in your earphones.
#
#   tools/sing_to_synth.sh demo            # automated test: built-in phrase -> synth, PASS/FAIL report
#   tools/sing_to_synth.sh live            # sing! (default)  Ctrl+C to stop
#   tools/sing_to_synth.sh wav take.wav    # play a recording through the chain
#   ... any extra args go to v2m_live, e.g.  live --preset 1 --transpose -12 --lookahead 30
#
# Env: SYNTH_DIR (default ~/git/synthUI), KEEP_SYNTH=1 keeps the synth open after demo/wav.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SYNTH_DIR="${SYNTH_DIR:-$HOME/git/synthUI}"
LOGS="$ROOT/build/live-logs"
BUILD="$ROOT/build"

c_ok=$'\e[32m'; c_bad=$'\e[31m'; c_dim=$'\e[2m'; c_b=$'\e[1m'; c_0=$'\e[0m'
step() { printf '\n%s==> %s%s\n' "$c_b" "$*" "$c_0"; }
ok()   { printf '  %s✔%s %s\n' "$c_ok" "$c_0" "$*"; }
bad()  { printf '  %s✘%s %s\n' "$c_bad" "$c_0" "$*"; FAILED=1; }
die()  { bad "$*"; exit 1; }
FAILED=0

mode="${1:-live}"; [[ $# -gt 0 ]] && shift
case "$mode" in
  demo) SRC=(--demo) ;;
  live) SRC=() ;;
  wav)  [[ $# -gt 0 ]] || die "usage: $0 wav FILE"; SRC=(--wav "$(realpath "$1")"); shift ;;
  -h|--help) sed -n '2,9p' "$0"; exit 0 ;;
  *) die "unknown mode '$mode' (demo | live | wav FILE)" ;;
esac

V2M_PID=""; SYNTH_PID=""
cleanup() {
  [[ -n "$V2M_PID" ]] && kill -INT "$V2M_PID" 2>/dev/null
  if [[ -n "$SYNTH_PID" && "${KEEP_SYNTH:-0}" != 1 ]]; then
    pkill -TERM -P "$SYNTH_PID" 2>/dev/null; kill -TERM "$SYNTH_PID" 2>/dev/null
  fi
  wait 2>/dev/null
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# ---------------------------------------------------------------- 1. build
step "1/5  Build Voice2Midi live bridge"
command -v cmake >/dev/null || die "cmake not found"
[[ -f "$BUILD/CMakeCache.txt" ]] || cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null || die "cmake configure failed"
cmake --build "$BUILD" -j"$(nproc)" --target v2m_live >"$BUILD/v2m_live_build.log" 2>&1 \
  || { tail -20 "$BUILD/v2m_live_build.log"; die "build failed (see $BUILD/v2m_live_build.log)"; }
ok "built $BUILD/v2m_live"
mkdir -p "$LOGS"

# ---------------------------------------------------------------- 2. synth
step "2/5  Check synthUI at $SYNTH_DIR"
APP="$SYNTH_DIR/App"
[[ -d "$APP" ]] || die "synthUI not found (set SYNTH_DIR=/path/to/synthUI)"
[[ -x "$APP/node_modules/.bin/electron" ]] || { echo "  installing npm deps..."; (cd "$APP" && npm install) >"$LOGS/npm.log" 2>&1 || die "npm install failed"; }
if [[ ! -f "$APP/dist/main.js" || ! -f "$APP/dist/audioSystemNative.node" ]]; then
  echo "  building synthUI (first time only)..."
  (cd "$APP" && npm run build:native && npm run build) >"$LOGS/synth_build.log" 2>&1 || die "synthUI build failed (see $LOGS/synth_build.log)"
fi
ok "synthUI is built"
command -v aconnect >/dev/null || die "aconnect not found (sudo apt install alsa-utils)"
if pgrep -f "electron.*synthUI|synthUI.*electron" >/dev/null; then
  bad "a synthUI instance is already running - close it first (it chooses its MIDI port only at startup)"; exit 1
fi

# ---------------------------------------------------------------- 3. bridge
step "3/5  Start Voice2Midi (${mode})"
"$BUILD/v2m_live" "${SRC[@]}" --wait-listener --start-delay 1.5 "$@" &
V2M_PID=$!
for _ in $(seq 50); do aconnect -i 2>/dev/null | grep -q "'Voice2Midi'" && break; sleep 0.1; done
aconnect -i | grep -q "'Voice2Midi'" || die "Voice2Midi MIDI port did not appear"
ok "MIDI port 'Voice2Midi' is up"

# ---------------------------------------------------------------- 4. synth
step "4/5  Launch synthUI (log: $LOGS/synth.log)"
( cd "$APP" && exec ./node_modules/.bin/electron . --no-sandbox ) >"$LOGS/synth.log" 2>&1 &
SYNTH_PID=$!
for _ in $(seq 300); do grep -q "Opening MIDI port" "$LOGS/synth.log" && break; kill -0 $SYNTH_PID 2>/dev/null || break; sleep 0.1; done
port=$(grep -m1 "Opening MIDI port" "$LOGS/synth.log" | sed 's/.*Opening MIDI port: //')
if [[ -z "$port" ]]; then
  tail -15 "$LOGS/synth.log"; die "synthUI did not open a MIDI port (see $LOGS/synth.log)"
elif [[ "$port" == *Voice2Midi* ]]; then
  ok "synthUI opened our port: $port"
else
  printf '  %s!%s synthUI picked another port (%s); linking Voice2Midi to it directly\n' "$c_b" "$c_0" "$port"
  # The synth's RtMidi client that is actually listening (has a "Connected From").
  dest=$(aconnect -l | awk '/^client [0-9]+: .RtMidi Input Client/{c=$2; sub(":","",c)} /^ +[0-9]+ /{p=$1} /Connected From/{if(c!=""){print c":"p; exit}}')
  [[ -n "$dest" ]] && aconnect Voice2Midi:0 "$dest" && ok "linked Voice2Midi -> $dest" || bad "could not find the synth's MIDI input; connect manually with aconnect"
fi

# ---------------------------------------------------------------- 5. verify
step "5/5  Verify the connection"
linked=0
for _ in $(seq 100); do
  if aconnect -l | awk "/'Voice2Midi'/{f=1} f&&/Connecting To/{print; exit}" | grep -q .; then linked=1; break; fi
  sleep 0.1
done
[[ $linked == 1 ]] || die "no MIDI connection between Voice2Midi and synthUI"
ok "Voice2Midi -> synthUI MIDI link is live"
sleep 2  # synthUI (React StrictMode) may open its MIDI input a second time
links=$(aconnect -l | awk "/^client/{f=0} /'Voice2Midi'/{f=1} f&&/Connecting To/{n=gsub(/[0-9]+:[0-9]+/,\"&\")} END{print n+0}")
opens=$(grep -c "Opening MIDI port" "$LOGS/synth.log" || true)
if [[ "$links" == 1 ]]; then
  ok "exactly one MIDI connection"
elif [[ "${opens:-0}" -gt 1 ]]; then
  printf '  %s!%s synthUI opened its MIDI input %s times (React StrictMode double-init). The first\n' "$c_b" "$c_0" "$opens"
  printf '    instance has its audio stopped, so you hear each note once; its log shows everything twice.\n'
else
  bad "Voice2Midi has $links MIDI connections - the synth would receive duplicate notes"
fi

if [[ "$mode" == live ]]; then
  printf '\n  %s🎤 Sing now. Put your earphones on; the synth follows your voice.%s\n' "$c_b" "$c_0"
  printf '  %spitch -> notes + bend(±1),  loudness -> CC7 filter.  Ctrl+C to stop.%s\n\n' "$c_dim" "$c_0"
  wait "$V2M_PID"; V2M_PID=""
  exit 0
fi

# demo / wav: wait for the phrase to finish, then check the synth received everything.
wait "$V2M_PID"; V2M_PID=""
sleep 0.5
# (counts include the duplicate synth instance's log lines, if any)
bends=$(grep -c "Pitch bend:" "$LOGS/synth.log" || true)
ccs=$(grep -c "Control Change: 7 " "$LOGS/synth.log" || true)
crashed=0; kill -0 "$SYNTH_PID" 2>/dev/null || crashed=1

step "Result"
[[ $crashed == 0 ]] && ok "synthUI still running" || bad "synthUI exited during the test"
[[ ${bends:-0} -gt 100 ]] && ok "synth received pitch bend ($bends messages)" || bad "synth received too few pitch bends (${bends:-0})"
[[ ${ccs:-0} -gt 20 ]]    && ok "synth received loudness CC7 ($ccs messages)" || bad "synth received too few CC7 (${ccs:-0})"
if [[ $FAILED == 0 ]]; then printf '\n%sPASS%s - full chain audio -> Voice2Midi -> MIDI -> synthUI works\n' "$c_ok$c_b" "$c_0"
else printf '\n%sFAIL%s - see %s\n' "$c_bad$c_b" "$c_0" "$LOGS"; exit 1; fi
