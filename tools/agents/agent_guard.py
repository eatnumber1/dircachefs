#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Make a subagent of Claude Code's Agent tool pass admission first (F531).

A foreman's subagents (review agents and the like) run on the Claude pools
through the Agent tool, not through foreman.py, so admission.py never saw
them. Claude Code runs this tool as a PreToolUse hook on Agent: it reads the
hook's JSON on stdin and asks admission.py `check --model claude --priority
P` for the subagent. A refusal exits 2 with admission's reason on stderr,
which Claude Code shows the agent instead of starting the subagent; an
admitted subagent exits 0 and says nothing. See README.md in this directory
("agent_guard") for the hook configuration and its known gaps.

Every subagent of the Agent tool is a Claude one, so the model is `claude`
whatever `tool_input.model` says (an alias, a full id or `inherit`): only
the provider matters to the Claude pools. A reviewer (`dcfs-reviewer`,
`dcfs-style-reviewer`, by `tool_input.subagent_type`) is a deciding review:
priority 1 and `--deciding`, which skips the burn-rate refusal but never the
ceiling. Any other subagent is priority 3, as for foreman.py's new authoring.

Admission that cannot answer (it fails, it cannot be imported, or it does not
say `admitted: claude`) refuses, as it does for foreman.py. A hook input that
is not a JSON object with a `tool_input` object is no answer and refuses
too: a blocked Agent call is easy to recover from. A crash of
this script itself, or a run past the hook's timeout, blocks the call too:
settings.json sets `"onFailure": "block"` (Claude Code 2.1.295 and later;
the hooks reference, "Block the action when a hook fails"), and Main ruled it
so (Main, 2026-11-07: fail closed, as for a deciding job with no reading).
Admission reads local files and answers at once, so the timeout is 10 s, far
under the hooks' default of 600 s: a stalled admission is a failure, not
something to wait for.
"""

import io
import json
import os
import sys

DECIDING_AGENTS = ("dcfs-reviewer", "dcfs-style-reviewer")
DECIDING_PRIORITY = 1
ORDINARY_PRIORITY = 3
MODEL = "claude"
NO_ANSWER = "admission gave no answer (%s); the hook is failing closed"
# The sessions whose subagents are not asked of admission, by Claude Code
# session id (the hook input's `session_id`). The Concierge's, as quota
# architect under F1276 (russ, 2026-11-29: "Use Claude native subagents as
# needed to do the work"; then: "When I said to use subagents I meant
# native Claude ones outside of admission."). It goes when F1276 closes.
UNJUDGED_SESSIONS = frozenset({"e1064f16-88ad-474f-b8c1-95ae908c5b68"})


def admit_in_process(argv):
    """admission.main(argv) as (exit code, stdout, stderr). It is imported
    here, inside the guarded path, so that a failure to import it is no
    answer and refuses."""
    # Match the other host tools: isolated Python excludes adjacent modules.
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import admission  # noqa: PLC0415
    out, err = io.StringIO(), io.StringIO()
    code = admission.main(argv, out, err)
    return code, out.getvalue(), err.getvalue()


def refusal(tool_input, admit):
    """Why the subagent may not start, or None."""
    deciding = tool_input.get("subagent_type") in DECIDING_AGENTS
    argv = ["check", "--model", MODEL, "--priority",
            str(DECIDING_PRIORITY if deciding else ORDINARY_PRIORITY)]
    if deciding:
        argv.append("--deciding")
    try:
        code, out, err = admit(argv)
    except Exception as e:  # noqa: BLE001 - any failure is no answer.
        return NO_ANSWER % ("%s: %s" % (type(e).__name__, e))
    if code != 0:
        return err.strip() or NO_ANSWER % ("exit %s, no reason" % code)
    if "admitted: %s" % MODEL not in out.splitlines():
        return NO_ANSWER % ("no `admitted: %s`" % MODEL)
    return None


def main(stdin, stderr, admit=admit_in_process):
    try:
        hook = json.load(stdin)
    except ValueError:
        hook = None
    tool_input = hook.get("tool_input") if isinstance(hook, dict) else None
    if not isinstance(tool_input, dict):
        why = NO_ANSWER % "hook input not a JSON object with a tool_input"
    elif hook.get("tool_name") != "Agent":
        # The matcher is `Agent`, so this is not reached from settings.json.
        return 0
    elif hook.get("session_id") in UNJUDGED_SESSIONS:
        return 0
    else:
        why = refusal(tool_input, admit)
        if why is None:
            return 0
    stderr.write("agent_guard: the subagent is not started: %s. A foreman "
                 "job goes through foreman.py, which is judged by the same "
                 "admission.\n" % why)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.stdin, sys.stderr))
