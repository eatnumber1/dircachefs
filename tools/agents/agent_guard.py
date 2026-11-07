#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Make a subagent of Claude Code's Agent tool pass admission first.

A foreman's subagents (review agents and the like) run on the Claude pools
through the Agent tool, not through foreman.py, so admission.py never saw
them. Claude Code runs this tool as a PreToolUse hook on Agent: it reads the
hook's JSON on stdin and asks admission.py `check --model MODEL --priority P`
for the subagent. A refusal exits 2 with admission's reason on stderr, which
Claude Code shows the agent instead of starting the subagent; an admitted
subagent exits 0 and says nothing. See README.md in this directory
("agent_guard") for the hook configuration.

MODEL is `tool_input.model`, else the `model:` of the agent definition
`.claude/agents/NAME.md` for `tool_input.subagent_type`, else `claude` (the
subagent inherits its parent's model; only the provider matters to the Claude
pools). A reviewer (`dcfs-reviewer`, `dcfs-style-reviewer`) is a deciding
review: priority 1 and `--deciding`, which skips the burn-rate refusal but
never the ceiling. Any other subagent is priority 3, as foreman.py's new
authoring.

Admission that cannot answer (it fails, or does not say `admitted: MODEL`)
refuses, as it does for foreman.py. A hook input that is not JSON is allowed,
as bash_guard allows it: a failing hook can wedge the session.
"""

import io
import json
import os
import re
import sys

# Match the other host tools: isolated Python excludes adjacent modules.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import admission  # noqa: E402

DECIDING_AGENTS = ("dcfs-reviewer", "dcfs-style-reviewer")
DECIDING_PRIORITY = 1
ORDINARY_PRIORITY = 3
FALLBACK_MODEL = "claude"
AGENT_NAME = re.compile(r"[A-Za-z0-9_-]+")
FRONT_MODEL = re.compile(r"^model:\s*(\S+)\s*$", re.MULTILINE)


def definition_model(project, kind):
    """The `model:` in the front matter of the agent definition `kind`, or
    None."""
    if not project or not isinstance(kind, str) or not AGENT_NAME.fullmatch(
            kind):
        return None
    path = os.path.join(project, ".claude", "agents", kind + ".md")
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return None
    parts = text.split("---\n", 2)
    if len(parts) < 3 or parts[0] != "":
        return None
    found = FRONT_MODEL.search(parts[1])
    return found.group(1) if found else None


def admit_in_process(argv):
    """admission.main(argv) as (exit code, stdout, stderr)."""
    out, err = io.StringIO(), io.StringIO()
    code = admission.main(argv, out, err)
    return code, out.getvalue(), err.getvalue()


def refusal(tool_input, project, admit):
    """Why the subagent may not start, or None."""
    kind = tool_input.get("subagent_type")
    model = tool_input.get("model")
    if not isinstance(model, str) or not model:
        model = definition_model(project, kind) or FALLBACK_MODEL
    deciding = kind in DECIDING_AGENTS
    argv = ["check", "--model", model, "--priority",
            str(DECIDING_PRIORITY if deciding else ORDINARY_PRIORITY)]
    if deciding:
        argv.append("--deciding")
    try:
        code, out, err = admit(argv)
    except Exception as e:  # noqa: BLE001 - any failure is no answer.
        return "admission gave no answer (%s)" % type(e).__name__
    if code != 0:
        return err.strip() or (
            "admission gave no answer (exit %s, no reason)" % code)
    if "admitted: %s" % model not in out.splitlines():
        return "admission gave no answer (no `admitted: %s`)" % model
    return None


def main(stdin, stderr, environ, stdout=None, admit=admit_in_process):
    try:
        hook = json.load(stdin)
    except ValueError:
        hook = None
    if not isinstance(hook, dict):
        stderr.write("agent_guard: unreadable hook input, allowing\n")
        return 0
    tool_input = hook.get("tool_input")
    if hook.get("tool_name") != "Agent" or not isinstance(tool_input, dict):
        return 0
    why = refusal(tool_input, environ.get("CLAUDE_PROJECT_DIR"), admit)
    if why is None:
        return 0
    stderr.write("agent_guard: the subagent is not started: %s. A foreman "
                 "job goes through foreman.py, which is judged by the same "
                 "admission.\n" % why)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.stdin, sys.stderr, os.environ))
