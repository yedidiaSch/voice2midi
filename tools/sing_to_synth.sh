#!/usr/bin/env bash
# End-to-end harness: Voice2Midi -> a real synth. Sing into the mic, hear the synth.
#
#   tools/sing_to_synth.sh [options] MODE [extra v2m_live args]
#
#   MODE    demo          automated test: built-in phrase -> synth -> recorded -> verified (PASS/FAIL)
#           live          sing! (Ctrl+C to stop)
#           wav FILE      play a recording through the chain
#
#   --synth surge         Surge XT, reference synth, MPE, full expression (default)
#           synthui       ~/git/synthUI (Mono, bend ±1, loudness -> CC7)
#   --patch NAME          Surge patch: file path or name search, e.g. "Clarinet", "Saxus"
#                         (default: live/wav "Baritonosaurus Saxus", demo: Surge's init patch)
#
#   e.g.  tools/sing_to_synth.sh demo
#         tools/sing_to_synth.sh --patch Clarinet live --preset 1
#         tools/sing_to_synth.sh --synth synthui live
#
# Env: SYNTH_DIR (synthUI checkout = github.com/yedidiaSch/Mirage), SURGE_DIR (default ~/.local/opt/surge-xt), KEEP_SYNTH=1
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build"
LOGS="$BUILD/live-logs"
SYNTH_DIR="${SYNTH_DIR:-$HOME/git/synthUI}"
SURGE_DIR="${SURGE_DIR:-$HOME/.local/opt/surge-xt}"
SURGE_CLI="$SURGE_DIR/usr/bin/surge-xt-cli"

c_ok=$'\e[32m'; c_bad=$'\e[31m'; c_warn=$'\e[33m'; c_dim=$'\e[2m'; c_b=$'\e[1m'; c_0=$'\e[0m'
step() { printf '\n%s==> %s%s\n' "$c_b" "$*" "$c_0"; }
ok()   { printf '  %s✔%s %s\n' "$c_ok" "$c_0" "$*"; }
warn() { printf '  %s!%s %s\n' "$c_warn" "$c_0" "$*"; }
bad()  { printf '  %s✘%s %s\n' "$c_bad" "$c_0" "$*"; FAILED=1; }
die()  { bad "$*"; exit 1; }
usage() { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; }
FAILED=0

# ---------------------------------------------------------------- arguments
SYNTH=surge; PATCH=""; PATCH_FILE=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --synth) SYNTH="${2:-}"; shift 2 ;;
    --patch) PATCH="${2:-}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) break ;;
  esac
done
mode="${1:-live}"; [[ $# -gt 0 ]] && shift
case "$mode" in
  demo) SRC=(--demo) ;;
  live) SRC=() ;;
  wav)  [[ $# -gt 0 ]] || die "usage: $0 wav FILE"; SRC=(--wav "$(realpath "$1")"); shift ;;
  *) usage; exit 1 ;;
esac
[[ "$SYNTH" == surge || "$SYNTH" == synthui ]] || die "--synth must be surge or synthui"

V2M_PID=""; SYNTH_PID=""; REC_PID=""
cleanup() {
  [[ -n "$REC_PID" ]] && kill "$REC_PID" 2>/dev/null
  [[ -n "$V2M_PID" ]] && kill -INT "$V2M_PID" 2>/dev/null
  if [[ -n "$SYNTH_PID" && "${KEEP_SYNTH:-0}" != 1 ]]; then
    pkill -TERM -P "$SYNTH_PID" 2>/dev/null; kill -TERM "$SYNTH_PID" 2>/dev/null
  fi
  wait 2>/dev/null
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# Number of MIDI links leaving the Voice2Midi port.
v2m_links() { aconnect -l | awk "/^client/{f=0} /'Voice2Midi'/{f=1} f&&/Connecting To/{n+=gsub(/[0-9]+:[0-9]+/,\"&\")} END{print n+0}"; }

# ---------------------------------------------------------------- 1. build
step "1/5  Build Voice2Midi"
command -v cmake >/dev/null || die "cmake not found"
command -v aconnect >/dev/null || die "aconnect not found (sudo apt install alsa-utils)"
[[ -f "$BUILD/CMakeCache.txt" ]] || cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null || die "cmake configure failed"
cmake --build "$BUILD" -j"$(nproc)" --target v2m_live wav2mid >"$BUILD/v2m_live_build.log" 2>&1 \
  || { tail -20 "$BUILD/v2m_live_build.log"; die "build failed (see $BUILD/v2m_live_build.log)"; }
ok "built v2m_live + wav2mid"
mkdir -p "$LOGS"

# ---------------------------------------------------------------- 2. synth check
if [[ "$SYNTH" == surge ]]; then
  step "2/5  Check Surge XT"
  [[ -x "$SURGE_CLI" ]] || "$ROOT/tools/install_surge.sh" || die "Surge XT install failed"
  ok "Surge XT at $SURGE_DIR"
  # Resolve the patch.
  [[ -z "$PATCH" && "$mode" != demo ]] && PATCH="Baritonosaurus Saxus"
  PATCH_FILE=""
  if [[ -n "$PATCH" ]]; then
    if [[ -f "$PATCH" ]]; then PATCH_FILE="$(realpath "$PATCH")"
    else  # factory patches first, then 3rd-party
      for d in patches_factory patches_3rdparty; do
        PATCH_FILE=$(find "$SURGE_DIR/usr/share/surge-xt/$d" -iname "*${PATCH}*.fxp" 2>/dev/null | sort | head -1)
        [[ -n "$PATCH_FILE" ]] && break
      done
    fi
    [[ -n "$PATCH_FILE" ]] || die "no Surge patch matches '$PATCH'"
    ok "patch: $(basename "$PATCH_FILE" .fxp)"
  else
    ok "patch: Init (clean reference sound for verification)"
  fi
  V2M_ARGS=(--mpe)
else
  step "2/5  Check synthUI at $SYNTH_DIR"
  APP="$SYNTH_DIR/App"
  [[ -d "$APP" ]] || die "synthUI not found (set SYNTH_DIR=/path/to/synthUI)"
  [[ -x "$APP/node_modules/.bin/electron" ]] || { echo "  installing npm deps..."; (cd "$APP" && npm install) >"$LOGS/npm.log" 2>&1 || die "npm install failed"; }
  if [[ ! -f "$APP/dist/main.js" || ! -f "$APP/dist/audioSystemNative.node" ]]; then
    echo "  building synthUI (first time only)..."
    (cd "$APP" && npm run build:native && npm run build) >"$LOGS/synth_build.log" 2>&1 || die "synthUI build failed (see $LOGS/synth_build.log)"
  fi
  pgrep -f "synthUI/App/node_modules/.bin/electron" >/dev/null && die "synthUI is already running - close it first (it picks its MIDI port at startup)"
  ok "synthUI is built"
  V2M_ARGS=()   # v2m_live defaults are tuned for synthUI (Mono, bend ±1, CC7)
fi

# ---------------------------------------------------------------- 3. bridge
step "3/5  Start Voice2Midi ($mode)"
delay=3; [[ "$mode" == live ]] && delay=1   # demo/wav: give the recorder time to start
"$BUILD/v2m_live" "${SRC[@]}" "${V2M_ARGS[@]}" --wait-listener --start-delay "$delay" "$@" &
V2M_PID=$!
for _ in $(seq 50); do aconnect -i 2>/dev/null | grep -q "'Voice2Midi'" && break; sleep 0.1; done
aconnect -i | grep -q "'Voice2Midi'" || die "Voice2Midi MIDI port did not appear"
ok "MIDI port 'Voice2Midi' is up"

# ---------------------------------------------------------------- 4. synth
SYNTH_LOG="$LOGS/$SYNTH.log"
if [[ "$SYNTH" == surge ]]; then
  step "4/5  Launch Surge XT (log: $SYNTH_LOG)"
  idx=$("$SURGE_CLI" -l 2>/dev/null | sed -n 's/.*MIDI Device: \[\([0-9]*\)\] : Voice2Midi out.*/\1/p' | head -1)
  [[ -n "$idx" ]] || die "Surge cannot see the Voice2Midi MIDI port"
  args=(--midi-input="$idx" --audio-interface=0.0 --sample-rate=48000 --buffer-size=256 --no-stdin)
  [[ -n "$PATCH_FILE" ]] && args+=(--init-patch="$PATCH_FILE")
  "$SURGE_CLI" "${args[@]}" >"$SYNTH_LOG" 2>&1 &
  SYNTH_PID=$!
  for _ in $(seq 100); do grep -q "Audio Starting" "$SYNTH_LOG" && break; kill -0 $SYNTH_PID 2>/dev/null || break; sleep 0.1; done
  grep -q "Opened MIDI Input *: \[Voice2Midi out\]" "$SYNTH_LOG" || { tail -5 "$SYNTH_LOG"; die "Surge did not open the Voice2Midi port"; }
  ok "Surge opened 'Voice2Midi out' ($(grep -o 'Sample Rate [0-9]* Hz, Buffer Size [0-9]* samples' "$SYNTH_LOG"))"
else
  step "4/5  Launch synthUI (log: $SYNTH_LOG)"
  ( cd "$APP" && exec ./node_modules/.bin/electron . --no-sandbox ) >"$SYNTH_LOG" 2>&1 &
  SYNTH_PID=$!
  for _ in $(seq 300); do grep -q "Opening MIDI port" "$SYNTH_LOG" && break; kill -0 $SYNTH_PID 2>/dev/null || break; sleep 0.1; done
  port=$(grep -m1 "Opening MIDI port" "$SYNTH_LOG" | sed 's/.*Opening MIDI port: //')
  [[ -n "$port" ]] || { tail -15 "$SYNTH_LOG"; die "synthUI did not open a MIDI port"; }
  if [[ "$port" == *Voice2Midi* ]]; then ok "synthUI opened our port"
  else
    warn "synthUI picked another port ($port); linking Voice2Midi to it directly"
    dest=$(aconnect -l | awk '/^client [0-9]+: .RtMidi Input Client/{c=$2; sub(":","",c)} /^ +[0-9]+ /{p=$1} /Connected From/{if(c!=""){print c":"p; exit}}')
    [[ -n "$dest" ]] && aconnect Voice2Midi:0 "$dest" && ok "linked Voice2Midi -> $dest" || die "could not find synthUI's MIDI input"
  fi
fi

# ---------------------------------------------------------------- 5. verify link
step "5/5  Verify the MIDI link"
for _ in $(seq 100); do [[ $(v2m_links) -ge 1 ]] && break; sleep 0.1; done
[[ $(v2m_links) -ge 1 ]] || die "no MIDI connection from Voice2Midi to the synth"
sleep 1.5
links=$(v2m_links)
if [[ "$links" == 1 ]]; then ok "exactly one MIDI connection (no duplicated notes)"
elif [[ "$SYNTH" == synthui && $(grep -c "Opening MIDI port" "$SYNTH_LOG") -gt 1 ]]; then
  warn "synthUI opened its MIDI input twice (React StrictMode); the first instance is muted, so you hear each note once"
else bad "Voice2Midi has $links MIDI connections - the synth would receive every note $links times"
fi

# Record the synth's audio output for demo/wav (closed-loop verification).
REC=""
if [[ "$mode" != live ]] && command -v pw-record >/dev/null; then
  SINK=$(wpctl inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null | awk -F'"' '/node.name/{print $2; exit}')
  if [[ -n "$SINK" ]]; then
    REC="$LOGS/${SYNTH}_output.wav"
    pw-record -P stream.capture.sink=true --target "$SINK" --rate 48000 --channels 1 --format f32 "$REC" >"$LOGS/record.log" 2>&1 &
    REC_PID=$!
  fi
fi

if [[ "$mode" == live ]]; then
  printf '\n  %s🎤 Sing now. Put your earphones on; the synth follows your voice.%s\n' "$c_b" "$c_0"
  if [[ "$SYNTH" == surge ]]; then
    printf '  %sMPE: pitch -> notes + bend (±48), loudness -> pressure, brightness -> CC74.  Ctrl+C to stop.%s\n\n' "$c_dim" "$c_0"
  else
    printf '  %spitch -> notes + bend (±1), loudness -> CC7 filter.  Ctrl+C to stop.%s\n\n' "$c_dim" "$c_0"
  fi
  wait "$V2M_PID"; V2M_PID=""
  exit 0
fi

wait "$V2M_PID"; V2M_PID=""
sleep 1.2   # let the release tail reach the recorder
[[ -n "$REC_PID" ]] && { kill "$REC_PID" 2>/dev/null; wait "$REC_PID" 2>/dev/null; REC_PID=""; }

step "Result"
kill -0 "$SYNTH_PID" 2>/dev/null && ok "synth still running" || bad "synth exited during the test"
if [[ "$mode" == demo && -n "$REC" && -s "$REC" ]]; then
  if python3 "$ROOT/tools/verify_render.py" "$BUILD/wav2mid" "$REC"; then ok "the synth played back exactly what was sent"
  elif [[ -n "$PATCH_FILE" ]]; then
    warn "custom patch: reverb/unison/timbre blur the analysis, so this check is informational only."
    warn "for a strict check run 'demo' without --patch (recording: $REC)"
  else bad "the synth's output does not match what was sent (recording: $REC)"; fi
elif [[ -n "$REC" ]]; then
  ok "synth output recorded: $REC"
fi
if [[ "$SYNTH" == synthui ]]; then
  bends=$(grep -c "Pitch bend:" "$SYNTH_LOG" || true)
  [[ ${bends:-0} -gt 100 ]] && ok "synthUI received pitch bend ($bends log lines)" || bad "synthUI received too few pitch bends (${bends:-0})"
fi

if [[ $FAILED == 0 ]]; then printf '\n%sPASS%s - audio -> Voice2Midi -> MIDI -> %s works\n' "$c_ok$c_b" "$c_0" "$SYNTH"
else printf '\n%sFAIL%s - logs in %s\n' "$c_bad$c_b" "$c_0" "$LOGS"; exit 1; fi
