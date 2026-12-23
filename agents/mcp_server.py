#!/usr/bin/env python3
"""The only way an agent acts outside its files: fixed checks and messages.

A minimal MCP server on stdio. There is deliberately no shell and no "wait for a
reply" tool: every call returns by itself, so agents cannot block each other.
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common  # noqa: E402
import roster  # noqa: E402

ME, TREE = os.environ["CREW_AGENT"], os.environ["CREW_TREE"]
RUN, BATCH = int(os.environ["CREW_RUN"]), int(os.environ["CREW_BATCH"])

S = {"type": "string"}
TOOLS = {
    "build": ("Configure and build the core, tools and tests of your worktree.", {}, []),
    "test": ("Build, then run ctest and tests/test_*.py.", {}, []),
    "build_plugin": ("Build the JUCE plugin (slow, minutes).", {}, []),
    "score": ("Score your built wav2mid on real singing (tuning singers only). Build first. "
              "params: optional engine parameters such as strict=0.25, live=1 or auto-tune=1.",
              {"params": {"type": "array", "items": S}}, []),
    "send_message": ("Send a message to another agent or to 'manager'. It is delivered when they next run; "
                     "nobody waits for an answer.",
                     {"to": {"type": "string", "enum": [*roster.AGENTS, roster.MANAGER]},
                      "kind": {"type": "string", "enum": ["info", "request", "defect", "question"]}, "body": S},
                     ["to", "kind", "body"]),
    "read_inbox": ("Read new messages, if any. Returns at once.", {}, []),
}
if ME == "metrics":
    TOOLS["eval_tool"] = ("Run YOUR copy of tools/v2m_eval.py with these arguments (add --wav2mid build/core/wav2mid).",
                          {"args": {"type": "array", "items": S}}, ["args"])

if ME == "plugin":
    TOOLS["snapshot"] = ("Build the plugin and run your `editor_snapshot` executable with an output folder as argument. "
                         "Then look at the PNG files with Read.", {}, [])


def call(name, a):
    if name not in TOOLS:
        return "unknown tool", True
    if name == "build":
        ok, out = common.build(TREE)
    elif name == "build_plugin":
        ok, out = common.build(TREE, plugin=True)
    elif name == "snapshot":
        ok, out = common.snapshot(TREE)
    elif name == "test":
        ok, out = common.test(TREE)
    elif name == "score":
        brief, out = common.score(TREE, "tune", [str(p) for p in a.get("params") or []])
        ok = brief is not None
    elif name == "eval_tool":
        code, out = common.sandboxed(TREE, ["python3", "tools/v2m_eval.py", *map(str, a["args"])], 600)
        ok, out = code == 0, common.tail(out)
    elif name == "send_message":
        err = common.send(ME, a["to"], a["kind"], a["body"], BATCH, RUN)
        ok, out = err is None, err or "sent"
    else:
        rows = common.inbox(ME)
        ok, out = True, "\n\n".join(f"[{r['kind']}] from {r['sender']}: {r['body']}" for r in rows) or "no new messages"
    return out, not ok


def main():
    for line in sys.stdin:
        try:
            m = json.loads(line)
        except ValueError:
            continue
        if "id" not in m:
            continue
        r, method, p = {"jsonrpc": "2.0", "id": m["id"]}, m.get("method"), m.get("params") or {}
        if method == "initialize":
            r["result"] = {"protocolVersion": p.get("protocolVersion", "2025-06-18"), "capabilities": {"tools": {}},
                           "serverInfo": {"name": "crew", "version": "1"}}
        elif method == "tools/list":
            r["result"] = {"tools": [{"name": n, "description": d, "inputSchema":
                           {"type": "object", "properties": props, "required": req}}
                           for n, (d, props, req) in TOOLS.items()]}
        elif method == "tools/call":
            try:
                out, err = call(p.get("name"), p.get("arguments") or {})
            except Exception as e:  # a broken call must answer, or the agent would hang
                out, err = f"{type(e).__name__}: {e}", True
            r["result"] = {"content": [{"type": "text", "text": out}], "isError": err}
        elif method == "ping":
            r["result"] = {}
        else:
            r["error"] = {"code": -32601, "message": "method not found"}
        print(json.dumps(r), flush=True)


if __name__ == "__main__":
    main()
