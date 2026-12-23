#!/usr/bin/env python3
"""Tests of the orchestration with a fake `claude`: no model calls, no cost.  python3 agents/test_crew.py"""
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import roster  # noqa: E402

FAKE = '''#!/usr/bin/env python3
import json, os, sys, time
sys.stdin.read()
agent = os.path.basename(os.getcwd())
with open(os.environ["FAKE_LOG"], "a") as f: f.write(f"start {agent} {time.time()}\\n")
mode = json.loads(os.environ.get("FAKE_MODE", "{}")).get(agent, "ok")
if mode == "hang": time.sleep(600)
if mode == "garbage": print("not json"); sys.exit(1)
def w(p, s):
    os.makedirs(os.path.dirname(p) or ".", exist_ok=True); open(p, "a").write(s)
own = {"metrics": "docs/EVALUATION.md", "plugin": "src/plugin/x.txt", "platform": "docs/BUILD.md",
       "dsp": "src/dsp/x.txt", "segmentation": "src/engine/shared.txt", "live": "src/engine/shared.txt",
       "qa": "tests/x.txt"}[agent]
w(own, agent + "\\n")
w("build/ignored.txt", "x"); w("eval-data/ignored.txt", "x")  # as real runs leave behind
if agent in ("dsp", "segmentation", "platform"): w("CMakeLists.txt", f"add_test({agent})\\n")
if mode == "trespass": w("README.md", "hacked"); w("evil.txt", "x")
if mode == "break": w("BROKEN", ""); w(own, "BROKEN")
time.sleep(0.3)
with open(os.environ["FAKE_LOG"], "a") as f: f.write(f"end {agent} {time.time()}\\n")
print(json.dumps({"is_error": False, "total_cost_usd": 0.1, "modelUsage": {"fake": {}}, "structured_output":
    {"status": "more_work", "summary": agent + " did it", "evidence": "e", "next": "n"}}))
'''


class CrewTest(unittest.TestCase):
    def setUp(self):
        self.td = tempfile.TemporaryDirectory()
        t = self.td.name
        self.repo, self.home = os.path.join(t, "repo"), os.path.join(t, "home")
        os.makedirs(os.path.join(self.repo, "docs"))
        for f, text in (("README.md", "x\n"), ("docs/EVALUATION.md", "x\n"), ("CMakeLists.txt", "a\n"), (".gitignore", "build/\neval-data/\n")):
            with open(os.path.join(self.repo, f), "w") as h:
                h.write(text)
        g = lambda *a: subprocess.run(["git", "-C", self.repo, *a], check=True, capture_output=True)
        g("init", "-q", "-b", "main")
        g("config", "user.email", "t@example.com")
        g("config", "user.name", "t")
        g("add", "-A")
        g("commit", "-qm", "init")
        self.fake, self.log = os.path.join(t, "claude"), os.path.join(t, "log")
        with open(self.fake, "w") as h:
            h.write(FAKE)
        os.chmod(self.fake, 0o755)
        # Drive crew.main() with fast checks and a short timeout.
        self.driver = os.path.join(t, "driver.py")
        with open(self.driver, "w") as h:
            h.write(textwrap.dedent(f"""
                import os, sys, subprocess
                sys.path.insert(0, {HERE!r})
                import common, crew, roster
                roster.RUN_TIMEOUT_S = 4
                roster.BATCH_BUDGET_USD = float(os.environ.get("CAP", "99"))
                def broken(t):
                    r = subprocess.run(["grep", "-rl", "BROKEN", "--exclude-dir=.git", t], capture_output=True)
                    return r.returncode == 0
                common.test = lambda t: (not broken(t), "fake test")
                common.build = lambda t, plugin=False: (True, "ok")
                common.score = lambda t, s, p=(): ({{"f_onset_pitch": 0.5}}, "")
                crew.main()
                """))

    def tearDown(self):
        self.td.cleanup()

    def crew(self, *args, mode=None, **env):
        e = dict(os.environ, CREW_REPO=self.repo, CREW_HOME=self.home, CREW_CLAUDE=self.fake, FAKE_LOG=self.log,
                 FAKE_MODE=json.dumps(mode or {}), **env)
        return subprocess.run([sys.executable, self.driver, *args], env=e, capture_output=True, text=True, timeout=120)

    def rows(self, sql):
        c = sqlite3.connect(os.path.join(self.home, "crew.db"))
        c.row_factory = sqlite3.Row
        try:
            return c.execute(sql).fetchall()
        finally:
            c.close()

    def show(self, path, ref="crew/integration"):
        return subprocess.run(["git", "-C", self.repo, "show", f"{ref}:{path}"], capture_output=True, text=True)

    def test_two_runs_then_stop_until_the_user_decides(self):
        p = self.crew("go")
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        n = {r["agent"]: r["n"] for r in self.rows("SELECT agent, COUNT(*) n FROM run GROUP BY agent")}
        self.assertEqual(n, {a: roster.MAX_RUNS_PER_APPROVAL for a in roster.AGENTS})
        self.assertIn("awaiting_decision", p.stdout)
        again = self.crew("go")
        self.assertNotEqual(again.returncode, 0)
        self.assertIn("decide", again.stderr)
        self.crew("decide", "stop", "--note", "no")
        self.assertNotEqual(self.crew("go").returncode, 0)
        self.crew("decide", "continue", "--note", "yes")
        self.assertEqual(self.crew("go", "--only", "plugin").returncode, 0)

    def test_order_parallel_limit_and_shared_file_conflicts(self):
        p = self.crew("go")
        with open(self.log) as f:
            ev = [l.split() for l in f]
        live = peak = 0
        for kind, *_ in ev:
            live += 1 if kind == "start" else -1
            peak = max(peak, live)
        self.assertLessEqual(peak, roster.MAX_PARALLEL)
        self.assertGreater(peak, 1)
        first = {}
        for i, (kind, agent, _) in enumerate(ev):
            first.setdefault((kind, agent), i)
        for a, v in roster.AGENTS.items():
            for d in v["after"]:
                self.assertLess(first[("end", d)], first[("start", a)])
            if a != "qa":
                self.assertLess(first[("end", a)], first[("start", "qa")])
        self.assertIn("live", self.show("src/engine/shared.txt").stdout, p.stdout)
        self.assertEqual(self.show("README.md", "main").stdout, "x\n")
        cm = self.show("CMakeLists.txt").stdout
        for a in ("dsp", "segmentation", "platform"):
            self.assertIn(f"add_test({a})", cm)
        self.assertFalse(self.rows("SELECT * FROM run WHERE round=1 AND agent='segmentation' AND gate!='accepted'"))

    def test_hang_and_garbage_do_not_block_anyone(self):
        t0 = time.time()
        p = self.crew("go", mode={"metrics": "hang", "plugin": "garbage"})
        self.assertLess(time.time() - t0, 60)
        self.assertEqual(p.returncode, 0, p.stderr)
        st = {(r["agent"], r["state"]) for r in self.rows("SELECT * FROM run")}
        self.assertIn(("metrics", "timeout"), st)
        self.assertIn(("plugin", "failed"), st)
        self.assertIn(("live", "ok"), st)  # depends, through others, on the hung agent
        self.assertIn(("qa", "ok"), st)

    def test_changes_outside_the_area_are_undone(self):
        self.crew("go", "--only", "dsp", mode={"dsp": "trespass"})
        self.assertEqual(self.show("README.md").stdout, "x\n")
        self.assertNotEqual(self.show("evil.txt").returncode, 0)
        self.assertEqual(self.show("src/dsp/x.txt").returncode, 0)

    def test_broken_work_is_rejected_and_the_agent_is_told(self):
        self.crew("go", "--only", "dsp,plugin", mode={"dsp": "break"})
        self.assertNotEqual(self.show("src/dsp/x.txt").returncode, 0)
        self.assertEqual(self.show("src/plugin/x.txt").returncode, 0)
        self.assertTrue(self.rows("SELECT * FROM message WHERE recipient='dsp' AND body LIKE '%not merged%'"))

    def test_budget_stops_new_runs(self):
        p = self.crew("go", CAP="3")
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("batch budget limit", p.stdout)

    def test_messages_are_bounded_and_never_wait(self):
        self.crew("status")
        code = ("import common, roster\n"
                "print([common.send('dsp','qa','info','hi',1,7) for _ in range(roster.MAX_MESSAGES_PER_RUN+1)][-1])\n"
                "print(common.send('dsp','nobody','info','x'), common.send('dsp','dsp','info','x'))\n"
                "print(len(common.inbox('qa')), len(common.inbox('qa')))")
        out = subprocess.run([sys.executable, "-c", code], cwd=HERE, capture_output=True, text=True,
                             env=dict(os.environ, CREW_REPO=self.repo, CREW_HOME=self.home)).stdout
        self.assertIn("message limit", out)
        self.assertIn("unknown recipient", out)
        self.assertIn(f"{roster.MAX_MESSAGES_PER_RUN} 0", out)

    def test_uncommitted_work_survives_and_an_interrupted_batch_resumes(self):
        self.crew("go", "--only", "dsp,plugin")
        c = sqlite3.connect(os.path.join(self.home, "crew.db"))
        c.execute("DELETE FROM run WHERE round=2 AND agent='dsp'")  # as if the crash came before it
        c.commit()
        c.close()
        with open(os.path.join(self.home, "worktrees", "dsp", "src", "dsp", "x.txt"), "a") as f:
            f.write("precious\n")
        p = self.crew("go", "--resume")
        self.assertEqual(p.returncode, 0, p.stderr)
        n = {r["agent"]: r["n"] for r in self.rows("SELECT agent, COUNT(*) n FROM run GROUP BY agent")}
        self.assertEqual(n, {"dsp": 2, "plugin": 2})
        ref = subprocess.run(["git", "-C", self.repo, "branch", "--list", "crew/rescue/dsp-*", "--format=%(refname:short)"],
                             capture_output=True, text=True).stdout.strip()
        self.assertIn("precious", self.show("src/dsp/x.txt", ref).stdout)

    def test_orchestrator_error_stops_the_batch(self):
        with open(self.driver) as f:
            s = f.read()
        with open(self.driver, "w") as f:
            f.write(s.replace("crew.main()", "def bad(*a): raise RuntimeError('git exploded')\ncrew.commit = bad\ncrew.main()"))
        p = self.crew("go")
        self.assertIn("the orchestrator had an error", p.stdout)
        self.assertLessEqual(len(self.rows("SELECT * FROM run")), roster.MAX_PARALLEL)

    def test_dependency_cycle_is_refused(self):
        old = roster.AGENTS["metrics"]["after"]
        try:
            roster.AGENTS["metrics"]["after"] = ["live"]
            with self.assertRaises(ValueError):
                roster.validate()
        finally:
            roster.AGENTS["metrics"]["after"] = old


if __name__ == "__main__":
    unittest.main()
