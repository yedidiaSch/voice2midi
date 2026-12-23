"""Shared by crew.py and the agents' MCP server: paths, message bus, checks."""
import json
import os
import re
import signal
import sqlite3
import subprocess
import sys
import time

import roster

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.environ.get("CREW_REPO") or os.path.dirname(HERE)
HOME = os.environ.get("CREW_HOME") or os.path.join(os.path.dirname(REPO), os.path.basename(REPO) + "-crew")
WORKTREES = os.path.join(HOME, "worktrees")
LOGS = os.path.join(HOME, "logs")
DB = os.path.join(HOME, "crew.db")
# The judge is a pinned evaluator. The manager updates it by hand between batches, after review.
JUDGE = os.path.join(HOME, "judge")
if not os.path.isdir(JUDGE):
    JUDGE = REPO

SCHEMA = """
CREATE TABLE IF NOT EXISTS batch(id INTEGER PRIMARY KEY, state TEXT, started REAL, ended REAL,
  goal TEXT, agents TEXT, decision TEXT);
CREATE TABLE IF NOT EXISTS run(id INTEGER PRIMARY KEY, batch INT, round INT, agent TEXT, state TEXT,
  started REAL, ended REAL, cost REAL DEFAULT 0, model TEXT, summary TEXT, detail TEXT, gate TEXT);
CREATE TABLE IF NOT EXISTS message(id INTEGER PRIMARY KEY, at REAL, batch INT, run INT, sender TEXT,
  recipient TEXT, kind TEXT, body TEXT, read_at REAL);
"""


def db():
    c = sqlite3.connect(DB, timeout=15, isolation_level=None)
    c.row_factory = sqlite3.Row
    return c


def init():
    for d in (HOME, WORKTREES, LOGS):
        os.makedirs(d, exist_ok=True)
    c = db()
    c.executescript("PRAGMA journal_mode=WAL;" + SCHEMA)
    c.close()


# ---------------------------------------------------------------- messages
def send(sender, recipient, kind, body, batch=None, run=None):
    """Store a message. Never waits for the recipient. Returns an error string or None."""
    if recipient != roster.MANAGER and recipient not in roster.AGENTS:
        return f"unknown recipient {recipient!r}"
    if recipient == sender:
        return "cannot message yourself"
    body = (body or "").strip()
    if not body:
        return "empty message"
    c = db()
    try:
        c.execute("BEGIN IMMEDIATE")
        if run is not None:
            n = c.execute("SELECT COUNT(*) FROM message WHERE run=? AND sender=?", (run, sender)).fetchone()[0]
            if n >= roster.MAX_MESSAGES_PER_RUN:
                c.execute("ROLLBACK")
                return f"message limit reached ({roster.MAX_MESSAGES_PER_RUN} per run)"
        c.execute("INSERT INTO message(at,batch,run,sender,recipient,kind,body) VALUES(?,?,?,?,?,?,?)",
                  (time.time(), batch, run, sender, recipient, kind, body[:roster.MAX_MESSAGE_CHARS]))
        c.execute("COMMIT")
    finally:
        c.close()
    return None


def inbox(who, mark=True):
    c = db()
    try:
        c.execute("BEGIN IMMEDIATE")
        rows = c.execute("SELECT * FROM message WHERE recipient=? AND read_at IS NULL ORDER BY id", (who,)).fetchall()
        if mark and rows:
            c.executemany("UPDATE message SET read_at=? WHERE id=?", [(time.time(), r["id"]) for r in rows])
        c.execute("COMMIT")
        return rows
    finally:
        c.close()


# ---------------------------------------------------------------- processes
def clean_env(extra=None):
    """The environment without anything that looks like a credential of another service."""
    keep = re.compile(r"^(ANTHROPIC|CLAUDE)")
    bad = re.compile(r"KEY|TOKEN|SECRET|PASSW|CREDENTIAL", re.I)
    env = {k: v for k, v in os.environ.items() if keep.match(k) or not bad.search(k)}
    env.update(extra or {})
    return env


def run_proc(cmd, cwd, timeout, env=None, stdin=None, stdout=None, stderr=subprocess.STDOUT):
    """Run in its own process group. A timeout kills the whole group. Returns (code, output)."""
    out = stdout or subprocess.PIPE
    # pdeathsig: the child dies with us, so a crash leaves no orphan agent running.
    p = subprocess.Popen(["setpriv", "--pdeathsig", "KILL", *cmd], cwd=cwd, env=env, text=True,
                         stdin=subprocess.PIPE if stdin is not None else subprocess.DEVNULL,
                         stdout=out, stderr=stderr, start_new_session=True)
    try:
        text, _ = p.communicate(stdin, timeout=timeout)
        return p.returncode, text or ""
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        try:
            text, _ = p.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            text = ""
        return 124, (text or "") + f"\n[killed after {timeout:.0f} s]"


# ---------------------------------------------------------------- checks
def sandboxed(tree, cmd, timeout):
    """Run code that agents wrote: writes stay in the worktree, reads exclude $HOME, no TCP."""
    home = os.path.join(tree, "build", "home")
    tmp = os.path.join(tree, "build", "tmp")
    os.makedirs(home, exist_ok=True)
    os.makedirs(tmp, exist_ok=True)
    env = {"PATH": "/usr/local/bin:/usr/bin:/bin", "HOME": home, "TMPDIR": tmp, "LANG": "C.UTF-8",
           "PYTHONDONTWRITEBYTECODE": "1"}
    full = [sys.executable, "-I", os.path.join(HERE, "sandbox.py"), "--rw", tree,
            "--ro", os.path.join(REPO, "eval-data"), "--ro", JUDGE, "--", *cmd]
    return run_proc(full, tree, timeout, env=env)


def tail(text, n=4000):
    return text if len(text) <= n else "[...]\n" + text[-n:]


def build(tree, plugin=False):
    b = os.path.join(tree, "build", "plugin" if plugin else "core")
    cfg = ["cmake", "-S", tree, "-B", b, "-DCMAKE_BUILD_TYPE=Release", f"-DV2M_BUILD_PLUGIN={'ON' if plugin else 'OFF'}"]
    code, out = sandboxed(tree, cfg, 300)
    if code == 0:
        code, o2 = sandboxed(tree, ["cmake", "--build", b, "-j", "4"], 900)
        out += o2
    if code == 0:
        warn = [l for l in out.splitlines() if "warning:" in l and "third_party" not in l and "lto" not in l]
        return True, "build ok" + ("\nwarnings:\n" + "\n".join(warn[:20]) if warn else ", no warnings")
    errs = [l for l in out.splitlines() if re.search(r"error|undefined reference|sandbox:", l, re.I)]
    return False, f"build FAILED (exit {code})\n" + "\n".join(errs[:30]) + "\n" + tail(out, 2500)


def snapshot(tree):
    """Render the plugin editor off screen with the agent's own tool. PNGs land in build/snapshots/."""
    ok, msg = build(tree, plugin=True)
    if not ok:
        return ok, msg
    out = os.path.join(tree, "build", "snapshots")
    os.makedirs(out, exist_ok=True)
    exe = [os.path.join(d, "editor_snapshot") for d, _, fs in os.walk(os.path.join(tree, "build", "plugin"))
           if "editor_snapshot" in fs]
    if not exe:
        return False, "no executable named editor_snapshot was built"
    code, text = sandboxed(tree, [exe[0], out], 60)
    return code == 0, f"exit {code}\n{tail(text)}\nfiles: " + ", ".join("build/snapshots/" + f for f in sorted(os.listdir(out)))


def test(tree):
    ok, msg = build(tree)
    if not ok:
        return ok, msg
    code, out = sandboxed(tree, ["ctest", "--test-dir", os.path.join(tree, "build", "core"),
                                 "--output-on-failure", "--timeout", "120"], 600)
    if code == 0 and os.path.isdir(os.path.join(tree, "tests")) and \
            any(re.match(r"test_.*\.py$", f) for f in os.listdir(os.path.join(tree, "tests"))):
        code, o2 = sandboxed(tree, ["python3", "-m", "unittest", "discover", "-s", "tests", "-p", "test_*.py"], 300)
        out += o2
    return code == 0, ("tests passed\n" if code == 0 else f"tests FAILED (exit {code})\n") + tail(out)


def score(tree, split, params=()):
    """Score with the pinned evaluator, so no agent can change its own judge."""
    out = os.path.join(tree, "build", f"score-{split}.json")
    cmd = ["python3", os.path.join(JUDGE, "tools", "v2m_eval.py"), "run", "--split", split, "-j", "4", "--out", out,
           "--wav2mid", os.path.join(tree, "build", "core", "wav2mid")]
    for p in params:
        cmd += ["-p", p]
    code, text = sandboxed(tree, cmd, 600)
    if code != 0:
        return None, "scoring FAILED\n" + tail(text, 2000)
    with open(out) as f:
        s = json.load(f)["summary"]
    brief = {"latency_ms": s["latency_ms"]}
    for name, e in s["sets"].items():
        if "notes" in e:
            brief.update({k: e["notes"][k] for k in ("f_onset_pitch", "f_with_offset", "split_rate", "missed_rate",
                                                       "spurious_per_min")})
            brief.update({k: v for k, v in (e.get("fidelity") or {}).items() if k in ("cents_median", "dyn_corr")})
        if "counts" in e:
            brief["my_voice_count_error"] = e["counts"]["abs_count_error"]
            brief["my_voice_vibrato"] = e["counts"]["detail"].get("vibrato")
    return brief, text
