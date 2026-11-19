#!/usr/bin/env python3
"""Play a synth with your voice. No tests, no reports - just sing.

    tools/play.py                 # sing -> Surge XT (earphones on!)
    tools/play.py --notes         # a new note for every pitch (default: smooth glide)
    tools/play.py --sound Flute   # start with a sound whose name contains "Flute"

While playing:   n / p = next / previous sound     q = quit
Extra v2m_live options can follow --, e.g.  tools/play.py -- --transpose 12
"""
import argparse
import os
import select
import signal
import subprocess
import sys
import termios
import time
import tty

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
SURGE_DIR = os.environ.get("SURGE_DIR", os.path.expanduser("~/.local/opt/surge-xt"))
SURGE_CLI = os.path.join(SURGE_DIR, "usr/bin/surge-xt-cli")
PATCHES = os.path.join(SURGE_DIR, "usr/share/surge-xt/patches_factory")

# Sounds that respond well to a voice (MPE pressure / bend). Missing ones are skipped.
SOUNDS = [
    "MPE/Baritonosaurus Saxus", "Winds/Clarinet", "Winds/Flute 1", "Leads/Classic Lead 1",
    "MPE/Lead With A Bell Attack", "Brass/Synth Brass 1", "Winds/Dreamy Flute", "MPE/Bloom",
    "Leads/Gliss Lead", "Keys/Organ 1", "Pads/Choir Pad Thing", "MPE/The Elephant Told You",
]


def log(msg):
    sys.stdout.write("\r\033[2K" + msg + "\n")
    sys.stdout.flush()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--notes", action="store_true", help="new note per pitch instead of one gliding note")
    ap.add_argument("--sound", default="", help="start with the first sound whose name contains this")
    ap.add_argument("v2m_args", nargs="*")
    args = ap.parse_args()

    # Build + synth (first run only takes time).
    if not os.path.exists(os.path.join(BUILD, "CMakeCache.txt")):
        subprocess.run(["cmake", "-S", ROOT, "-B", BUILD, "-DCMAKE_BUILD_TYPE=Release"], check=True, stdout=subprocess.DEVNULL)
    if subprocess.run(["cmake", "--build", BUILD, "-j", str(os.cpu_count() or 4), "--target", "v2m_live"],
                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        sys.exit("build failed - run: cmake --build build --target v2m_live")
    if not os.access(SURGE_CLI, os.X_OK):
        subprocess.run([os.path.join(ROOT, "tools/install_surge.sh")], check=True)

    sounds = [s for s in SOUNDS if os.path.exists(os.path.join(PATCHES, s + ".fxp"))]
    cur = next((i for i, s in enumerate(sounds) if args.sound.lower() in s.lower()), 0) if args.sound else 0

    logdir = os.path.join(BUILD, "live-logs")
    os.makedirs(logdir, exist_ok=True)
    v2m_cmd = [os.path.join(BUILD, "v2m_live"), "--mpe", "--wait-listener", "--start-delay", "0.3"]
    if not args.notes:
        v2m_cmd.append("--glide")
    v2m = subprocess.Popen(v2m_cmd + args.v2m_args)   # shares the terminal: its status line is the display
    surge = None

    def start_surge(i):
        nonlocal surge
        if surge and surge.poll() is None:
            surge.send_signal(signal.SIGINT)
            try:
                surge.wait(timeout=3)
            except subprocess.TimeoutExpired:
                surge.kill()
        listing = subprocess.run([SURGE_CLI, "-l"], capture_output=True, text=True).stdout
        idx = next((l.split("[")[1].split("]")[0] for l in listing.splitlines()
                    if "MIDI Device" in l and "Voice2Midi out" in l), None)
        if idx is None:
            log("! Surge can't see the Voice2Midi port")
            return
        surge = subprocess.Popen([SURGE_CLI, f"--midi-input={idx}", "--audio-interface=0.0", "--sample-rate=48000",
                                  "--buffer-size=256", "--no-stdin",
                                  f"--init-patch={os.path.join(PATCHES, sounds[i] + '.fxp')}"],
                                 stdout=open(os.path.join(logdir, "play_surge.log"), "w"), stderr=subprocess.STDOUT)
        log(f"♪ sound {i + 1}/{len(sounds)}: {sounds[i].split('/')[-1]}   (n/p change, q quit)")

    # Wait for the MIDI port, then start the synth.
    for _ in range(50):
        if "'Voice2Midi'" in subprocess.run(["aconnect", "-i"], capture_output=True, text=True).stdout:
            break
        time.sleep(0.1)
    print("\n  🎧 Earphones on, then sing. " + ("Notes mode." if args.notes else "Glide mode: the synth follows your exact pitch."))
    start_surge(cur)

    fd = sys.stdin.fileno()
    old = termios.tcgetattr(fd) if sys.stdin.isatty() else None
    try:
        if old:
            tty.setcbreak(fd)
        while v2m.poll() is None:
            r, _, _ = select.select([sys.stdin], [], [], 0.2)
            if not r:
                if surge and surge.poll() is not None:
                    log("! synth stopped - restarting")
                    start_surge(cur)
                continue
            k = sys.stdin.read(1).lower()
            if k == "q":
                break
            if k in ("n", "p"):
                cur = (cur + (1 if k == "n" else -1)) % len(sounds)
                start_surge(cur)
    except KeyboardInterrupt:
        pass
    finally:
        if old:
            termios.tcsetattr(fd, termios.TCSADRAIN, old)
        for p in (v2m, surge):
            if p and p.poll() is None:
                p.send_signal(signal.SIGINT)
        for p in (v2m, surge):
            if p:
                try:
                    p.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    p.kill()
        print()


if __name__ == "__main__":
    main()
