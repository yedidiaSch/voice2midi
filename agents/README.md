# Headless agent crew

Seven headless Claude Code agents (`claude -p`, model in `roster.py`) improve Voice2Midi in
parallel. `crew.py` orchestrates them, and stops for a human decision after every batch.

```bash
agents/crew.py go                        # one batch: at most 2 runs per agent, then it stops
agents/crew.py status                    # report; also saved as status-batchN.md
agents/crew.py decide continue --note "..."   # the user's decision; without it `go` refuses
agents/crew.py send dsp "..."            # manager -> agent, read at its next run
python3 agents/test_crew.py              # orchestration tests with a fake claude, no cost
```

| Agent | Area | Starts after |
|---|---|---|
| metrics | evaluator, expression metric, regression gate | |
| dsp | pitch front end | metrics |
| segmentation | note decisions, tuning reference | metrics |
| live | low-latency segmenter | segmentation, dsp |
| plugin | editor, presets | |
| platform | CI, builds | metrics |
| qa | tests, a verdict per agent | everybody, last in each round |

## Why it cannot get stuck

- No agent can wait for another. Messages go into SQLite and are read at the next run, or with
  a `read_inbox` call that returns at once.
- "Starts after" means after the other is *over*: accepted, failed or timed out. Cycles are refused.
- Every run has a time limit that kills its process group. Every check has one too.
- If the orchestrator itself fails (git, not an agent), it starts no more runs. Uncommitted work is saved on
  `crew/rescue/*` before any reset. `go --resume` finishes an interrupted batch with the runs it has left.
- One orchestrator at a time, by a file lock that the OS releases on a crash.
- Hard limits in `roster.py`: runs per approval, parallel runs, time, budget, messages per run.

## Isolation

- Each agent works in its own git worktree under `../voice2midi-crew/`, on a branch `crew/<agent>`.
- No shell, no git, no web. File tools are confined to the worktree. Everything else goes through
  `mcp_server.py`: build, test, score, messages.
- Code the agents wrote runs under Landlock (`sandbox.py`): it writes only inside the worktree, cannot
  read the home directory, and has no TCP.
- Changes outside an agent's area are undone. Work is merged into `crew/integration` only if it
  builds and passes the tests. `main` is never touched and nothing is pushed.
- Scoring uses a pinned evaluator (`../voice2midi-crew/judge`, updated by hand after review), so no agent can
  change its own judge. Agents see
  the tuning singers; the held-out singers are scored only at the merge.
