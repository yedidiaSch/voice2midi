#!/usr/bin/env python3
"""Play a synth with your voice. No tests, no reports - just sing.

    tools/play.py                 # sing -> Surge XT with its full GUI (earphones on!)
    tools/play.py --notes         # a new note for every pitch (default: smooth glide)
    tools/play.py --no-gui        # headless Surge; n/p switch between 12 voice-friendly sounds
    tools/play.py --no-gui --sound Flute

With the GUI, pick sounds in Surge's patch browser and tweak anything while you sing.
q (in this terminal) = quit
Extra v2m_live options can follow --, e.g.  tools/play.py -- --transpose 12
"""
import argparse
import os
import shutil
import xml.etree.ElementTree as ET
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
SURGE_GUI = os.path.join(SURGE_DIR, "usr/bin/Surge XT")
SURGE_SETTINGS = os.path.expanduser("~/.config/Surge XT.settings")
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


def v2m_client_id():
    out = subprocess.run(["aconnect", "-i"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        if line.startswith("client ") and "'Voice2Midi'" in line:
            return int(line.split()[1].rstrip(":"))
    return None


def configure_surge_gui(client_id):
    """Enable the Voice2Midi port as MIDI input in the Surge XT standalone settings.

    JUCE identifies ALSA ports as "<client>-<port>", and the client number can change
    between runs, so this is refreshed before every launch. Other settings are kept;
    the original file is backed up once to 'Surge XT.settings.bak'."""
    out_name = None
    for line in subprocess.run([SURGE_CLI, "-l"], capture_output=True, text=True).stdout.splitlines():
        if "Output Audio Device: [0.0]" in line:  # the ALSA default device (PipeWire)
            out_name = line.split(": ALSA.", 1)[1].strip()
    if os.path.exists(SURGE_SETTINGS):
        if not os.path.exists(SURGE_SETTINGS + ".bak"):
            shutil.copy2(SURGE_SETTINGS, SURGE_SETTINGS + ".bak")
        try:
            root = ET.parse(SURGE_SETTINGS).getroot()
        except ET.ParseError:
            root = ET.Element("PROPERTIES")
    else:
        root = ET.Element("PROPERTIES")

    value = next((v for v in root.findall("VALUE") if v.get("name") == "audioSetup"), None)
    if value is None:
        value = ET.SubElement(root, "VALUE", name="audioSetup")
    setup = value.find("DEVICESETUP")
    if setup is None:  # first run: sensible defaults (48 kHz, 256 frames, default output, no audio input)
        setup = ET.SubElement(value, "DEVICESETUP", deviceType="ALSA", audioOutputDeviceName=out_name or "",
                              audioInputDeviceName="", audioDeviceRate="48000", audioDeviceBufferSize="256")
    for m in list(setup.findall("MIDIINPUT")):
        if "Voice2Midi" in (m.get("name") or ""):
            setup.remove(m)
    ET.SubElement(setup, "MIDIINPUT", name="Voice2Midi out", identifier=f"{client_id}-0")
    os.makedirs(os.path.dirname(SURGE_SETTINGS), exist_ok=True)
    ET.ElementTree(root).write(SURGE_SETTINGS, encoding="UTF-8", xml_declaration=True)


def linked_to_synth():
    """True when the Voice2Midi port has a subscriber (the synth)."""
    out = subprocess.run(["aconnect", "-l"], capture_output=True, text=True).stdout
    block = out.split("'Voice2Midi'", 1)[1].split("\nclient ", 1)[0] if "'Voice2Midi'" in out else ""
    return "Connecting To" in block


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--notes", action="store_true", help="new note per pitch instead of one gliding note")
    ap.add_argument("--sound", default="", help="(--no-gui) start with the first sound whose name contains this")
    ap.add_argument("--no-gui", action="store_true", help="headless Surge (switch sounds with n/p)")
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
    gui = None
    if args.no_gui:
        start_surge(cur)
    else:
        cid = v2m_client_id()
        if cid is None:
            sys.exit("Voice2Midi MIDI port did not appear")
        configure_surge_gui(cid)
        gui = subprocess.Popen([SURGE_GUI], stdout=open(os.path.join(logdir, "play_surge_gui.log"), "w"),
                               stderr=subprocess.STDOUT)
        for _ in range(100):
            if linked_to_synth():
                break
            time.sleep(0.1)
        if linked_to_synth():
            log("♪ Surge XT window is open and listening. Pick sounds in its patch browser.   (q quits)")
        else:
            log("! Surge didn't connect. In Surge: Options > Audio/MIDI Settings > enable 'Voice2Midi out'.")
        surge = gui

    fd = sys.stdin.fileno()
    old = termios.tcgetattr(fd) if sys.stdin.isatty() else None
    try:
        if old:
            tty.setcbreak(fd)
        while v2m.poll() is None:
            r, _, _ = select.select([sys.stdin], [], [], 0.2)
            if not r:
                if surge and surge.poll() is not None:
                    if gui:  # the user closed the Surge window: we're done
                        break
                    log("! synth stopped - restarting")
                    start_surge(cur)
                continue
            k = sys.stdin.read(1).lower()
            if k == "q":
                break
            if k in ("n", "p") and not gui:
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
