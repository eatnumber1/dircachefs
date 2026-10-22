# SPDX-License-Identifier: MIT
"""Exports trial sessions' final answers and costs into the repository."""
import json
import os
import subprocess
import sys

OUT = sys.argv[1]
SESSIONS = sys.argv[2]


def messages(session):
    path = "/tmp/opencode/export-%s.json" % session
    with open(path, "w") as f:
        subprocess.run(["opencode", "api", "get",
                        "/api/session/%s/message" % session],
                       stdout=f, stderr=subprocess.DEVNULL, check=False)
    with open(path) as f:
        try:
            return json.load(f)["data"]
        except (json.JSONDecodeError, KeyError):
            return []


def main():
    os.makedirs(OUT, exist_ok=True)
    rows = []
    with open(SESSIONS) as f:
        next(f)
        for line in f:
            task, model, session = line.rstrip("\n").split("\t")
            data = messages(session)
            asst = [m for m in data if m.get("type") == "assistant"]
            cost = sum(m.get("cost") or 0 for m in asst)
            out_tokens = sum((m.get("tokens") or {}).get("output", 0)
                             for m in asst)
            # Every text part, oldest first: a model may write its answer in
            # an earlier message and end with a closing line only.
            parts = []
            for m in reversed(asst):
                parts += [c["text"] for c in m.get("content", [])
                          if c.get("type") == "text"
                          and c.get("text", "").strip()]
            final = "\n\n---\n\n".join(parts)
            done = any(m.get("type") == "idle" for m in data)
            tag = model.replace("/", "_").replace("#", "_")
            name = "%s-%s.md" % (task, tag)
            with open(os.path.join(OUT, name), "w") as f:
                f.write("# %s, %s\n\nSession %s; cost $%.4f; steps %d.\n\n%s\n"
                        % (task, model, session, cost, len(asst), final))
            rows.append((task, model, session, "%.4f" % cost, str(len(asst)),
                         str(out_tokens), "done" if done else "running",
                         str(len(final))))
    with open(os.path.join(OUT, "runs.tsv"), "w") as f:
        f.write("task\tmodel\tsession\tcost_usd\tsteps\toutput_tokens\tstate"
                "\tanswer_chars\n")
        for r in rows:
            f.write("\t".join(r) + "\n")


main()
