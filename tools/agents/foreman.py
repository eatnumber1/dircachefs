# SPDX-License-Identifier: MIT
"""Foreman: runs queued steps end to end on Gemini or Claude in a lane.

Harness tool, not part of dcfs; see tools/agents/README.md. Drives worker
and review/fix rounds via agy in stream-json mode, holding stdin open until
JOB-COMPLETE is signaled. With --single it runs the one worker session and
nothing else; with --read-only as well it runs in agy plan mode, leaves the
lane's git state alone and saves its text, minus the JOB-COMPLETE line, as
report.md. It refuses to start (exit 2, nothing changed) when the Gemini
weekly pool is under --min-weekly-pct, and --parent records the delegating
step in the ledger row.

The Claude Code CLI is a second backend (--backend, or a Claude model name):
the same held-open stream-json loop and JOB-COMPLETE convention, single and
read-only runs only. The quota guard then reads the Claude subscription's
weekly meter (claude_usage.py) against the same --min-weekly-pct. It needs
claude CLI 2.1.259 or later (--permission-prompts).
"""

import argparse
import dataclasses
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time

DEFAULT_MODEL = "gemini-3.8-flash-medium"
# Refuse to start only when the Gemini weekly pool is effectively empty (a
# 429 mid-run hangs foreman). The pools are meant to be spent down, so
# callers size a stricter threshold to the job with --min-weekly-pct.
DEFAULT_MIN_WEEKLY_PCT = 1
DEFAULT_FOREMAN_BASE = (
    "/tmp/claude-1000/-home-russ-Sources-dircachefs/"
    "4cb5bd53-9fd3-4845-aa05-5c5668254104/scratchpad/foreman"
)

# Model names that select the Claude backend under --backend auto: the CLI's
# aliases, and full names, which start with claude-.
CLAUDE_MODEL_ALIASES = ("haiku", "sonnet", "opus", "fable", "opusplan")
# Tools a Claude write job may use without a prompt. In acceptEdits mode file
# edits, and mkdir, mv, cp and the like, are auto-approved inside the working
# directory only, and other Bash commands prompt (the permission modes page,
# https://code.claude.com/docs/en/permission-modes, "Auto-approve file edits
# with acceptEdits mode"); "Bash" here allows every command, so Bash is not
# confined to the lane, as agy's --dangerously-skip-permissions is not.
CLAUDE_WRITE_TOOLS = "Bash,Read,Edit,Write,Glob,Grep,NotebookEdit"
# Tools through which a Claude session starts a subagent.
CLAUDE_SUBAGENT_TOOLS = ("Task", "Agent")
CLAUDE_LEDGER_AGENT = "claude-cli"

COMPLETION_INSTRUCTION = (
    "\n\nWhen all work is finished and every background command has reported "
    "back, print the line JOB-COMPLETE as the last thing you say."
)

# thinking_tokens is part of output_tokens, not an addition to it.
COUNT_KEYS = (
    "input_tokens",
    "output_tokens",
    "thinking_tokens",
    "cache_read_tokens",
    "total_tokens",
)

# Tools through which a Gemini session starts a subagent; see README.
SUBAGENT_TOOLS = ("invoke_subagent", "browser_subagent")


@dataclasses.dataclass
class SessionUsage:
    """Token counts and model of one agy session."""

    model: str = ""
    counts: dict = dataclasses.field(
        default_factory=lambda: {k: 0 for k in COUNT_KEYS}
    )
    subagent_calls: int = 0
    duration_s: float = 0.0
    # Claude sessions (backend "claude") only: input written to the prompt
    # cache, and the CLI's own cost figure (a client-side list-price estimate,
    # not what the subscription is charged); None when the CLI never said.
    backend: str = "agy"
    requested_model: str = ""
    cache_creation_tokens: int | None = 0
    cost_usd: float | None = 0.0
    permission_denials: list = dataclasses.field(default_factory=list)


def parse_stream_usage(jsonl_path):
    """Reads a stream-json recording and returns its SessionUsage.

    Counts come from the result event's usage; without a result event (agy
    died) they are the sum of the step_update usage fields.
    """
    usage = SessionUsage()
    step_sum = {k: 0 for k in COUNT_KEYS}
    result_usage = None
    with open(jsonl_path, "r", encoding="utf-8") as f:
        for line in f:
            try:
                data = json.loads(line)
            except json.JSONDecodeError:
                continue
            event = data.get("event")
            if event == "init":
                usage.model = data.get("init", {}).get("model", "")
            elif event == "result":
                result = data.get("result", {})
                result_usage = result.get("usage")
                usage.duration_s = float(result.get("duration_seconds") or 0)
            elif event == "step_update":
                su = data.get("step_update", {})
                if su.get("tool_name") in SUBAGENT_TOOLS:
                    usage.subagent_calls += 1
                for k in COUNT_KEYS:
                    step_sum[k] += (su.get("usage") or {}).get(k, 0)
    source = result_usage if result_usage is not None else step_sum
    usage.counts = {k: int(source.get(k, 0)) for k in COUNT_KEYS}
    return usage


def choose_backend(backend, model):
    """Returns "agy" or "claude": backend as given, or by the model name."""
    if backend != "auto":
        return backend
    name = model.split("[")[0]
    if name in CLAUDE_MODEL_ALIASES or name.startswith("claude-"):
        return "claude"
    return "agy"


def describe_denial(denial):
    """Returns one line naming a tool call the CLI refused."""
    tool = denial.get("tool_name") or "unknown tool"
    detail = json.dumps(denial.get("tool_input") or {}, sort_keys=True)
    return f"{tool} {detail}"


def parse_claude_stream_usage(jsonl_path):
    """Reads a Claude stream-json recording and returns its SessionUsage.

    Source: the Agent SDK's cost tracking page,
    https://code.claude.com/docs/en/agent-sdk/cost-tracking. In streaming
    input mode every turn emits a result event. Its usage covers that turn's
    main agent loop only, so usage is summed over every result; its
    total_cost_usd and modelUsage are running totals of the whole call, so
    cost and the model names come from the last result. The model is the keys
    of that modelUsage joined with "+", which is what answered (an alias in
    --model can be answered by another model); without it, the model of the
    last assistant message, then the init event's (the requested one).

    Without a result event (the CLI died) only input and cache tokens are
    known, from the distinct assistant message ids: a message's output_tokens
    is a placeholder, so output, thinking, total tokens and cost are None
    (unknown, not 0). total_tokens is input plus output; cache reads and
    cache creation are kept apart, as the ledger has columns for them.
    The scope of a result's duration_ms (that turn, or the call so far) is
    undocumented: the SDK reference
    (https://code.claude.com/docs/en/agent-sdk/typescript, SDKResultMessage)
    only lists it. duration_s is the last result's value, which is the
    whole call if it is a running total, and the last turn's if it is not;
    a sum would be wrong in the first case.
    Permission denials are the results' permission_denials (tool_name,
    tool_use_id, tool_input), once per tool call; the SDK reference calls
    them the authoritative record. The permission_denied system event is
    best-effort and has no tool_input, so it is not used here.
    """
    usage = SessionUsage(backend="claude")
    message_usage = {}
    results = []
    message_model = ""
    denials = {}
    with open(jsonl_path, "r", encoding="utf-8") as f:
        for line in f:
            try:
                data = json.loads(line)
            except json.JSONDecodeError:
                continue
            kind = data.get("type")
            if kind == "system" and data.get("subtype") == "init":
                usage.requested_model = data.get("model", "")
            elif kind == "result":
                results.append(data)
                for denial in data.get("permission_denials") or []:
                    denials.setdefault(
                        denial.get("tool_use_id") or json.dumps(denial),
                        denial,
                    )
            elif kind == "assistant":
                message = data.get("message", {})
                if message.get("usage") and message.get("id"):
                    message_usage[message["id"]] = message["usage"]
                message_model = message.get("model") or message_model
                if data.get("parent_tool_use_id") is None:
                    for block in message.get("content") or []:
                        if (block.get("type") == "tool_use"
                                and block.get("name") in CLAUDE_SUBAGENT_TOOLS):
                            usage.subagent_calls += 1
    usage.permission_denials = [describe_denial(d) for d in denials.values()]
    sources = [r.get("usage") or {} for r in results]
    if results:
        last = results[-1]
        usage.cost_usd = float(last.get("total_cost_usd") or 0)
        usage.duration_s = float(last.get("duration_ms") or 0) / 1000
        answered = "+".join(last.get("modelUsage") or {})
    else:
        sources = list(message_usage.values())
        usage.cost_usd = None
        answered = ""
    usage.model = (
        answered or message_model or usage.requested_model
    )
    totals = {"in": 0, "out": 0, "think": 0, "read": 0, "create": 0}
    for u in sources:
        totals["in"] += u.get("input_tokens", 0)
        totals["out"] += u.get("output_tokens", 0)
        totals["think"] += (u.get("output_tokens_details") or {}).get(
            "thinking_tokens", 0
        )
        totals["read"] += u.get("cache_read_input_tokens", 0)
        totals["create"] += u.get("cache_creation_input_tokens", 0)
    known = bool(results)
    usage.counts = {
        "input_tokens": totals["in"],
        "output_tokens": totals["out"] if known else None,
        "thinking_tokens": totals["think"] if known else None,
        "cache_read_tokens": totals["read"],
        "total_tokens": totals["in"] + totals["out"] if known else None,
    }
    usage.cache_creation_tokens = totals["create"]
    return usage


def parse_review_json(text):
    """Returns the JSON object agy printed in text, or None."""
    try:
        parsed = json.loads(text)
    except ValueError:
        return None
    return parsed if isinstance(parsed, dict) else None


def add_session(sessions, role, name, model, usage):
    """Appends one session record; role is worker, fix, review or single."""
    record = {
        "role": role,
        "name": name,
        "model": usage.model or model,
        "usage": dict(usage.counts),
        "subagent_calls": usage.subagent_calls,
        "duration_s": usage.duration_s,
    }
    if usage.backend == "claude":
        record["requested_model"] = usage.requested_model or model
        record["cache_creation_tokens"] = usage.cache_creation_tokens
        record["cost_usd"] = usage.cost_usd
        if usage.permission_denials:
            record["permission_denials"] = usage.permission_denials
    sessions.append(record)


def sum_known(values):
    """Returns the sum of values, or None when any of them is unknown."""
    return None if any(v is None for v in values) else sum(values)


def build_tokens(sessions):
    """Returns the tokens.json document for the recorded sessions.

    A count that is unknown (None) in any session is unknown in the total.
    """
    total = {
        k: sum_known([s["usage"][k] for s in sessions]) for k in COUNT_KEYS
    }
    tokens = {
        "sessions": sessions,
        "total": total,
    }
    if any("cost_usd" in s for s in sessions):
        total["cache_creation_tokens"] = sum_known(
            [s.get("cache_creation_tokens", 0) for s in sessions]
        )
        total["cost_usd"] = sum_known(
            [s.get("cost_usd", 0) for s in sessions]
        )
    return tokens


def shown(count):
    """Returns a count as the tables show it."""
    return "unknown" if count is None else str(count)


def tokens_table(tokens):
    """Returns the markdown table of tokens.json's sessions."""
    lines = [
        "| role | model | input | output | thinking | cache read | total |",
        "|---|---|---|---|---|---|---|",
    ]
    for s in tokens["sessions"]:
        u = s["usage"]
        lines.append(
            f"| {s['role']} | {s['model']} | "
            + " | ".join(shown(u[k]) for k in COUNT_KEYS)
            + " |"
        )
    t = tokens["total"]
    lines.append(
        "| total | | " + " | ".join(shown(t[k]) for k in COUNT_KEYS) + " |"
    )
    if "cost_usd" in t:
        lines.append("")
        if t["cost_usd"] is None:
            lines.append("cost unknown (the CLI sent no result)")
        else:
            lines.append(
                f"cost ${t['cost_usd']:.4f} (the CLI's list-price estimate)"
            )
    return "\n".join(lines)


def record_ledger_row(
    step, model, mode, tokens, rounds, error, environ, parent=None,
    claude=False, effort=None, requested=None,
):
    """Adds this run's dispatch-ledger row through dashboard_lanes.py.

    A count that is unknown (a claude session the CLI never reported on) is
    left empty, never written as 0; model is what answered, requested what
    --model asked for.
    """
    total = tokens["total"]
    breakdown = "; ".join(
        f"{s['name']}={shown(s['usage']['total_tokens'])}"
        for s in tokens["sessions"]
    )

    def column(count):
        return "" if count is None else count

    # Cache creation is input too; only Claude sessions have any.
    created = total.get("cache_creation_tokens", 0) if claude else 0
    # Cache reads are part of tokens, as in the dashboard's rows for Claude
    # subagents.
    parts = [total["total_tokens"], total["cache_read_tokens"], created]
    notes = f"foreman mode={mode}; "
    if parent:
        notes += f"parent={parent}; "
    notes += breakdown
    if claude:
        cost = total["cost_usd"]
        notes += f"; cost_usd={'unknown' if cost is None else round(cost, 4)}"
        notes += f"; requested={requested}"
    if error:
        notes += "; failed"
    cmd = [
        sys.executable,
        "-I",
        os.path.join(os.path.dirname(os.path.abspath(__file__)),
                     "dashboard_lanes.py"),
        "ledger",
        "add",
        f"step={step}",
        f"agent={CLAUDE_LEDGER_AGENT if claude else 'agy'}",
        f"model={model}",
        f"tokens={column(sum_known(parts))}",
        f"duration_s={round(sum(s['duration_s'] for s in tokens['sessions']))}",
        f"input_tokens={column(total['input_tokens'])}",
        f"output_tokens={column(total['output_tokens'])}",
        f"cache_read_tokens={column(total['cache_read_tokens'])}",
        f"rounds={rounds}",
        f"notes={notes}",
    ]
    if claude:
        cmd.append(f"cache_creation_tokens={column(created)}")
        if effort:
            cmd.append(f"effort={effort}")
    res = subprocess.run(cmd, env=environ, capture_output=True, text=True)
    if res.returncode != 0 or res.stderr:
        print(
            f"foreman: ledger: exit {res.returncode}: {res.stderr.strip()}",
            file=sys.stderr,
        )


def default_out_dir(step, environ=os.environ):
    """Returns the output directory for foreman logs and summary."""
    base = environ.get("DCFS_FOREMAN_DIR")
    if not base:
        if os.path.isdir(DEFAULT_FOREMAN_BASE):
            base = DEFAULT_FOREMAN_BASE
        else:
            base = os.path.join(tempfile.gettempdir(), "foreman")
    return os.path.join(base, step)


def default_main_repo(environ):
    """Returns the main repository: $DCFS_MAIN_REPO, else ~/Sources/dircachefs.

    The convention of dashboard_lanes.py too. A lane is a full clone and so
    its own repository root, never the main repository.
    """
    return environ.get(
        "DCFS_MAIN_REPO", os.path.expanduser("~/Sources/dircachefs")
    )


def setup_git_branch(
    lane, branch, main_repo=None, git_bin="git", environ=os.environ
):
    """Fetches main and checks out a fresh branch at FETCH_HEAD."""
    if not main_repo:
        main_repo = default_main_repo(environ)
    subprocess.run(
        [git_bin, "fetch", "-q", main_repo, "main"],
        cwd=lane,
        check=True,
    )
    subprocess.run(
        [git_bin, "checkout", "-q", "-B", branch, "FETCH_HEAD"],
        cwd=lane,
        check=True,
    )
    return subprocess.check_output(
        [git_bin, "rev-parse", "HEAD"], cwd=lane, text=True
    ).strip()


def has_job_complete_line(text):
    """Returns True if some line of text is exactly JOB-COMPLETE, stripped."""
    return any(line.strip() == "JOB-COMPLETE" for line in text.split("\n"))


def read_usage(agy_bin, lane, timeout=120, environ=os.environ):
    """Reads usage via agy -p /usage and filters for Gemini Models."""
    cmd = [agy_bin, "-p", "/usage"]
    try:
        res = subprocess.run(
            cmd,
            cwd=lane,
            env=environ,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=timeout,
        )
    except (subprocess.SubprocessError, OSError) as e:
        return f"usage meter failed: {e}\n"
    lines = [
        line for line in res.stdout.splitlines() if "Gemini Models" in line
    ]
    return "\n".join(lines) + ("\n" if lines else "")


def weekly_remaining_pct(usage_text):
    """Returns the Gemini weekly pool's remaining percent, or None."""
    for line in usage_text.splitlines():
        parts = [p.strip() for p in line.split("\t")]
        if len(parts) >= 3 and "Weekly" in parts[1]:
            m = re.fullmatch(r"(\d+)%", parts[2])
            if m:
                return int(m.group(1))
    return None


def quota_refusal(usage_text, min_weekly_pct):
    """Returns why a run must not start on this meter reading, or None."""
    if min_weekly_pct <= 0:
        return None
    pct = weekly_remaining_pct(usage_text)
    if pct is None:
        return (
            "cannot read the Gemini weekly pool from the usage meter "
            f"({usage_text.strip() or 'no output'}); the pool is taken to "
            "be too low for this job; not starting."
        )
    if pct < min_weekly_pct:
        return (
            f"Gemini weekly pool has {pct}% left, under --min-weekly-pct "
            f"{min_weekly_pct}: the pool is too low for this job; not starting."
        )
    return None


def default_claude_usage_cmd(agents_dir):
    """Returns the command that prints the Claude subscription's /usage panel.

    agents_dir is the directory holding claude_usage.py.
    """
    return [sys.executable, "-I", os.path.join(agents_dir, "claude_usage.py")]


def read_claude_usage(usage_cmd, cwd, timeout=90, environ=os.environ):
    """Returns the /usage panel text, run in cwd (a directory claude trusts)."""
    try:
        # 1.11: a bounded wait. The usage panel is drawn by a pty that gives
        # no event for "drawn", and claude_usage.py itself bounds the wait at
        # 90 s (its lines 13-15); timeout is a hang guard of that size.
        res = subprocess.run(
            list(usage_cmd) + ["--cwd", cwd],
            env=environ,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
    except (subprocess.SubprocessError, OSError) as e:
        return f"usage meter failed: {e}\n"
    if res.returncode != 0:
        return (
            f"usage meter failed: exit {res.returncode}: "
            f"{res.stderr.strip()}\n"
        )
    return res.stdout


def claude_weekly_remaining_pct(panel_text):
    """Returns the all-models weekly quota's remaining percent, or None.

    The panel says how much is used; claude_usage.py's output can have lost
    its spaces ("Currentweek(allmodels)"), so spaces are optional here.
    """
    m = re.search(
        r"Current\s*week\s*\(all\s*models\)\D*?(\d+)%\s*used", panel_text
    )
    if not m:
        return None
    return 100 - int(m.group(1))


def claude_quota_refusal(panel_text, min_weekly_pct):
    """Returns why a Claude run must not start on this reading, or None."""
    if min_weekly_pct <= 0:
        return None
    pct = claude_weekly_remaining_pct(panel_text)
    if pct is None:
        return (
            "cannot read the Claude weekly quota from the usage meter "
            f"({panel_text.strip() or 'no output'}); the quota is taken to "
            "be too low for this job; not starting. The meter runs in "
            "$DCFS_MAIN_REPO (default ~/Sources/dircachefs), which claude "
            "must trust: accept its trust dialog once in an interactive "
            "claude there."
        )
    if pct < min_weekly_pct:
        return (
            f"Claude weekly quota has {pct}% left, under --min-weekly-pct "
            f"{min_weekly_pct}: the quota is too low for this job; "
            "not starting."
        )
    return None


def claude_command(claude_bin, model, effort, read_only):
    """Returns the argument vector of a held-open Claude stream-json session.

    Needs claude CLI 2.1.259 or later (--permission-prompts). Permission
    modes: the permission modes page,
    https://code.claude.com/docs/en/permission-modes. A survey runs in plan
    mode, which edits nothing. A write job runs in acceptEdits mode, whose
    file edits are confined to the working directory (the lane), and with no
    one to answer a prompt (--permission-prompts none) a call that is not
    allowed in advance is refused instead of hanging; CLAUDE_WRITE_TOOLS is
    what is allowed in advance. There is no --dangerously-skip-permissions.
    """
    cmd = [
        claude_bin,
        "-p",
        "--input-format",
        "stream-json",
        "--output-format",
        "stream-json",
        "--verbose",
        "--model",
        model,
    ]
    if effort:
        cmd += ["--effort", effort]
    if read_only:
        cmd += ["--permission-mode", "plan"]
    else:
        cmd += ["--permission-mode", "acceptEdits"]
    cmd += ["--permission-prompts", "none"]
    if not read_only:
        cmd += ["--allowedTools", CLAUDE_WRITE_TOOLS]
    return cmd


def close_stdin(proc):
    """Closes proc's stdin; a process that already exited is not an error."""
    try:
        proc.stdin.close()
    except BrokenPipeError:
        pass


def run_claude_session(
    claude_bin,
    model,
    effort,
    prompt,
    out_jsonl_path,
    out_txt_path,
    lane,
    read_only=False,
    environ=os.environ,
):
    """Runs a worker session of the Claude Code CLI in stream-json mode.

    The same loop as run_stream_session: the prompt, with the JOB-COMPLETE
    instruction, is one input line; stdin stays open; the events go to the
    .jsonl and the main agent's text (not a subagent's) to the .out; stdin is
    closed when that text has a line that is exactly JOB-COMPLETE. The CLI
    emits a result event at the end of every turn. One that ends the turn
    without JOB-COMPLETE also closes stdin, so the CLI finishes its
    background work and exits ("Background tasks at exit",
    https://code.claude.com/docs/en/headless) instead of waiting for input
    that never comes; the run then fails. An error result fails it too.

    Returns (success: bool, error_message: str | None).
    """
    cmd = claude_command(claude_bin, model, effort, read_only)
    input_event = (
        json.dumps({
            "type": "user",
            "message": {
                "role": "user",
                "content": prompt + COMPLETION_INSTRUCTION,
            },
        })
        + "\n"
    )
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        cwd=lane,
        env=environ,
        bufsize=1,
    )

    saw_job_complete = False
    error_result = None
    accumulated_response = ""
    try:
        try:
            proc.stdin.write(input_event)
            proc.stdin.flush()
        except BrokenPipeError:
            # claude exited without reading the prompt (it rejected a flag,
            # say). What it printed is read below, and its exit code ends
            # the run.
            pass
        with open(out_jsonl_path, "w", encoding="utf-8") as jsonl_f, open(
            out_txt_path, "w", encoding="utf-8"
        ) as txt_f:
            for line in proc.stdout:
                jsonl_f.write(line)
                jsonl_f.flush()
                line_str = line.strip()
                if not line_str:
                    continue
                try:
                    data = json.loads(line_str)
                except json.JSONDecodeError:
                    print(
                        f"foreman: undecodable claude event: {line_str}",
                        file=sys.stderr,
                    )
                    continue

                kind = data.get("type")
                if kind == "assistant" and (
                    data.get("parent_tool_use_id") is None
                ):
                    for block in data.get("message", {}).get("content") or []:
                        if block.get("type") != "text" or not block.get("text"):
                            continue
                        text = block["text"]
                        if not text.endswith("\n"):
                            text += "\n"
                        txt_f.write(text)
                        txt_f.flush()
                        accumulated_response += text
                    if not saw_job_complete and has_job_complete_line(
                        accumulated_response
                    ):
                        saw_job_complete = True
                        close_stdin(proc)
                elif (kind == "system"
                      and data.get("subtype") == "permission_denied"):
                    # Best-effort and without tool_input: a live line only.
                    # The record is the results' permission_denials.
                    print(
                        f"foreman: claude denied {data.get('tool_name')}: "
                        f"{data.get('message')}",
                        file=sys.stderr,
                    )
                elif kind == "result":
                    if data.get("is_error"):
                        error_result = (
                            f"claude result {data.get('subtype', 'error')}: "
                            f"{data.get('result') or 'is_error set'}"
                        )
                    if data.get("is_error") or not saw_job_complete:
                        close_stdin(proc)
    finally:
        proc.stdout.close()

    proc.wait()
    close_stdin(proc)

    if error_result:
        return False, error_result
    if not saw_job_complete:
        return (
            False,
            f"claude exited before JOB-COMPLETE (code {proc.returncode})",
        )
    if proc.returncode != 0:
        return False, f"claude exited with code {proc.returncode}"
    return True, None


def run_stream_session(
    agy_bin,
    model,
    prompt,
    out_jsonl_path,
    out_txt_path,
    lane,
    read_only=False,
    clock=time.time,
    environ=os.environ,
):
    """Runs a worker or fix agy session in stream-json mode.

    Starts agy with --input-format stream-json --output-format stream-json and
    -p=, writes prompt as one input line with JOB-COMPLETE instruction appended,
    keeps stdin open, reads stdout events line by line, writes events to .jsonl
    and agent text to .out, closes stdin when the agent text has a line that is
    exactly JOB-COMPLETE, and waits for agy to exit.

    Returns (success: bool, error_message: str | None).
    """
    del clock  # Clock parameter for consistency with injected harness tools.
    cmd = [
        agy_bin,
        "--model",
        model,
        "--dangerously-skip-permissions",
        "--input-format",
        "stream-json",
        "--output-format",
        "stream-json",
        "-p=",
    ]
    if read_only:
        cmd += ["--mode", "plan"]

    prompt_with_instruction = prompt + COMPLETION_INSTRUCTION
    input_event = (
        json.dumps({
            "event": "user",
            "message": {"content": prompt_with_instruction},
        })
        + "\n"
    )

    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        cwd=lane,
        env=environ,
        bufsize=1,
    )

    proc.stdin.write(input_event)
    proc.stdin.flush()

    saw_job_complete = False
    error_result = None
    accumulated_response = ""

    try:
        with open(out_jsonl_path, "w", encoding="utf-8") as jsonl_f, open(
            out_txt_path, "w", encoding="utf-8"
        ) as txt_f:
            for line in proc.stdout:
                jsonl_f.write(line)
                jsonl_f.flush()

                line_str = line.strip()
                if not line_str:
                    continue

                try:
                    data = json.loads(line_str)
                except json.JSONDecodeError:
                    print(f"foreman: undecodable agy event: {line_str}",
                          file=sys.stderr)
                    continue

                event = data.get("event")
                if event == "step_update":
                    su = data.get("step_update", {})
                    if su.get("step_type") == "agent_response":
                        text = su.get("text_delta", "")
                        if text:
                            txt_f.write(text)
                            txt_f.flush()
                            accumulated_response += text
                            if not saw_job_complete and has_job_complete_line(
                                accumulated_response
                            ):
                                saw_job_complete = True
                                proc.stdin.close()
                elif event == "result":
                    res = data.get("result", {})
                    if res.get("status") == "ERROR":
                        error_result = (
                            res.get("response") or "ERROR status in result"
                        )
                    if not accumulated_response and res.get("response"):
                        txt_f.write(res["response"])
                        txt_f.flush()
    finally:
        if proc.stdout:
            proc.stdout.close()

    proc.wait()
    proc.stdin.close()

    if error_result:
        return False, f"agy result ERROR: {error_result}"
    if not saw_job_complete:
        return False, f"agy exited before JOB-COMPLETE (code {proc.returncode})"
    if proc.returncode != 0:
        return False, f"agy exited with code {proc.returncode}"

    return True, None


def run_review(
    agy_bin,
    review_model,
    base,
    worker_prompt,
    out_review_path,
    lane,
    environ=os.environ,
):
    """Runs a read-only review session using -p --mode plan, JSON output.

    Writes the review text to out_review_path and the raw JSON beside it.
    Returns (ok, error, text, is_clean, usage).
    """
    review_prompt = (
        "Read-only review; do not modify anything and do not run builds. "
        "In the current directory (the dcfs repository), review "
        f"`git diff {base}"
        " HEAD` and any uncommitted changes against docs/style.md "
        "(sections 1.6, 1.9, 2, 3, 5, 7) and AGENTS.md, "
        "and against the task it was meant to do, which follows. "
        "List only real defects, each as `path:line \u2014 rule \u2014 defect"
        " \u2014 fix`. If there are none and the work is committed, reply with"
        f" the single word NONE.\n\nTASK:\n{worker_prompt}")
    cmd = [
        agy_bin,
        "-p",
        review_prompt,
        "--model",
        review_model,
        "--mode",
        "plan",
        "--output-format",
        "json",
    ]
    usage = SessionUsage(model=review_model)
    try:
        res = subprocess.run(
            cmd,
            cwd=lane,
            env=environ,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
    except (subprocess.SubprocessError, OSError) as e:
        with open(out_review_path, "w", encoding="utf-8") as f:
            f.write(str(e))
        return False, f"review failed to run: {e}", "", False, usage

    with open(
        os.path.splitext(out_review_path)[0] + ".json", "w", encoding="utf-8"
    ) as f:
        f.write(res.stdout)
    parsed = parse_review_json(res.stdout)
    if parsed is None:
        with open(out_review_path, "w", encoding="utf-8") as f:
            f.write(res.stdout + res.stderr)
        return (
            False,
            f"review output is not JSON (code {res.returncode})",
            res.stdout,
            False,
            usage,
        )
    text = parsed["response"]
    with open(out_review_path, "w", encoding="utf-8") as f:
        f.write(text if text.endswith("\n") else text + "\n")
    counts = parsed["usage"]
    usage.counts = {k: int(counts[k]) for k in COUNT_KEYS}
    usage.duration_s = float(parsed["duration_seconds"])
    if parsed["status"] == "ERROR":
        return False, f"review ERROR: {parsed['error']}", text, False, usage
    is_clean = any(line.strip() == "NONE" for line in text.splitlines())
    return True, None, text, is_clean, usage


def build_fix_prompt(branch, review_output, worker_prompt):
    """Builds prompt instructing worker to fix review findings."""
    return (
        "Do NOT run any bazel command before your changes are made, "
        "and run every command in the foreground. "
        f"In the current directory (the dcfs repository, branch {branch}), "
        "fix these review findings, then rerun the tests the task names "
        "in the foreground and commit (subject prefix as the task says, "
        "Co-Authored-By: Gemini <noreply@google.com>; never push, "
        "never touch Docker, no sleeps or retry loops). Findings:\n"
        f"{review_output}\n\n"
        "The task, for reference:\n"
        f"{worker_prompt}"
    )


def generate_summary(
    out_dir, step, lane, branch, base, git_bin="git", error_msg=None,
    tokens=None, single=False, read_only=False,
):
    """Generates summary.md matching run.sh formatting.

    A read-only run has no branch or commits: the summary says read-only and
    names the directory.
    """
    if read_only:
        lines = [f"# {step}", "", f"read-only run in {lane}"]
    else:
        lines = [f"# {step}", "", f"branch {branch} in {lane}, base {base}"]

    if error_msg:
        lines.extend(["", "## error", error_msg])

    if not read_only:
        commits = subprocess.check_output(
            [git_bin, "log", "--oneline", f"{base}..HEAD"],
            cwd=lane,
            text=True,
        )
        lines.extend(["", "## commits", commits.rstrip("\n")])

        uncommitted = subprocess.check_output(
            [git_bin, "status", "--short"],
            cwd=lane,
            text=True,
        )
        lines.extend(["", "## uncommitted", uncommitted.rstrip("\n")])

    if not single:
        review_files = []
        for f in os.listdir(out_dir):
            if f.startswith("review") and f.endswith(".out"):
                review_files.append(f)
        review_files.sort()
        last_review_text = ""
        if review_files:
            latest_review = os.path.join(out_dir, review_files[-1])
            with open(latest_review, "r", encoding="utf-8") as rf:
                rlines = rf.readlines()
                last_review_text = "".join(rlines[-40:]).rstrip("\n")
        lines.extend(["", "## last review", last_review_text])

    with open(os.path.join(out_dir, "usage.before"), "r",
              encoding="utf-8") as f:
        usage_before = f.read()
    with open(os.path.join(out_dir, "usage.after"), "r", encoding="utf-8") as f:
        usage_after = f.read()
    quota_text = (usage_before + usage_after).rstrip("\n")
    lines.extend(["", "## quota before / after", quota_text])
    if tokens is not None:
        lines.extend(["", "## tokens", tokens_table(tokens)])
        denials = [
            d for s in tokens["sessions"]
            for d in s.get("permission_denials", [])
        ]
        if denials:
            lines.extend(["", "## permission denials (calls claude refused)"])
            lines.extend(f"- {d}" for d in denials)

    summary_content = "\n".join(lines) + "\n"
    summary_path = os.path.join(out_dir, "summary.md")
    with open(summary_path, "w", encoding="utf-8") as f:
        f.write(summary_content)
    return summary_path


def save_report(out_dir):
    """Saves the worker's text, minus its JOB-COMPLETE line, as report.md."""
    with open(os.path.join(out_dir, "worker.out"), "r", encoding="utf-8") as f:
        kept = [line for line in f if line.strip() != "JOB-COMPLETE"]
    with open(os.path.join(out_dir, "report.md"), "w", encoding="utf-8") as f:
        f.writelines(kept)


def run_foreman(
    step,
    lane,
    branch,
    prompt_file,
    model=DEFAULT_MODEL,
    review_model=None,
    out_dir=None,
    agy_bin="agy",
    git_bin="git",
    single=False,
    read_only=False,
    parent=None,
    min_weekly_pct=DEFAULT_MIN_WEEKLY_PCT,
    clock=time.time,
    environ=os.environ,
    backend="auto",
    effort=None,
    claude_bin="claude",
    claude_usage_cmd=None,
    agents_dir=os.path.dirname(os.path.abspath(__file__)),
):
    """Runs one queued step end to end on Gemini or Claude in a lane.

    Before touching the lane it reads the usage meter and, when the Gemini
    weekly pool is under min_weekly_pct (0 turns the check off) or unreadable,
    prints why on stderr and returns 2 having done nothing else. parent names
    the step whose subagent delegated this run; it goes in the ledger row.

    With single, runs one held-open worker session and no review or fix rounds.
    With read_only (requires single), the worker runs in agy plan mode, nothing
    in lane changes (it is only the working directory, and branch is unused),
    and the worker's final text is saved as report.md.

    backend is "agy", "claude" or "auto" (by the model name). The claude
    backend needs single (main refuses the rest), reads the Claude weekly
    quota through claude_usage_cmd (default: claude_usage.py in agents_dir)
    in the main repository (a directory claude trusts; see default_main_repo)
    instead of agy's meter, and passes effort to the CLI; min_weekly_pct then
    applies to that quota, and 0 skips the meter altogether. It needs claude
    CLI 2.1.259 or later.
    """
    backend = choose_backend(backend, model)
    claude = backend == "claude"
    if single:
        mode = "read-only" if read_only else "single"
    else:
        mode = "orchestrator"
    if not review_model:
        review_model = model
    if not out_dir:
        out_dir = default_out_dir(step, environ=environ)

    with open(prompt_file, "r", encoding="utf-8") as f:
        worker_prompt = f.read()

    def read_meter():
        if not claude:
            return read_usage(agy_bin, lane, environ=environ)
        if min_weekly_pct <= 0:
            return ""
        return read_claude_usage(
            claude_usage_cmd or default_claude_usage_cmd(agents_dir),
            default_main_repo(environ),
            environ=environ,
        )

    ub = read_meter()
    refusal = (claude_quota_refusal if claude else quota_refusal)(
        ub, min_weekly_pct
    )
    if refusal:
        print(f"foreman: {refusal}", file=sys.stderr)
        return 2

    os.makedirs(out_dir, exist_ok=True)

    base = None
    if not read_only:
        base = setup_git_branch(
            lane=lane,
            branch=branch,
            git_bin=git_bin,
            environ=environ,
        )

    with open(os.path.join(out_dir, "usage.before"), "w",
              encoding="utf-8") as f:
        f.write(ub)

    sessions = []
    rounds = 0

    def finish(error=None):
        ua = read_meter()
        with open(os.path.join(out_dir, "usage.after"), "w",
                  encoding="utf-8") as f:
            f.write(ua)
        tokens = build_tokens(sessions)
        with open(
            os.path.join(out_dir, "tokens.json"), "w", encoding="utf-8"
        ) as f:
            json.dump(tokens, f, indent=2)
            f.write("\n")
        generate_summary(
            out_dir, step, lane, branch, base, git_bin=git_bin, error_msg=error,
            tokens=tokens, single=single, read_only=read_only,
        )
        record_ledger_row(
            step,
            sessions[0]["model"] if claude else model,
            mode, tokens, rounds, error, environ, parent=parent,
            claude=claude, effort=effort, requested=model,
        )
        return 1 if error else 0

    def run_session(role, name, prompt):
        if claude:
            jsonl = os.path.join(out_dir, f"{name}.jsonl")
            ok, err = run_claude_session(
                claude_bin=claude_bin,
                model=model,
                effort=effort,
                prompt=prompt,
                out_jsonl_path=jsonl,
                out_txt_path=os.path.join(out_dir, f"{name}.out"),
                lane=lane,
                read_only=read_only,
                environ=environ,
            )
            usage = parse_claude_stream_usage(jsonl)
            add_session(sessions, role, name, model, usage)
            for denial in usage.permission_denials:
                print(f"foreman: claude refused a call: {denial}",
                      file=sys.stderr)
            return ok, err
        ok, err = run_stream_session(
            agy_bin=agy_bin,
            model=model,
            prompt=prompt,
            out_jsonl_path=os.path.join(out_dir, f"{name}.jsonl"),
            out_txt_path=os.path.join(out_dir, f"{name}.out"),
            lane=lane,
            read_only=read_only,
            clock=clock,
            environ=environ,
        )
        add_session(
            sessions, role, name, model,
            parse_stream_usage(os.path.join(out_dir, f"{name}.jsonl")),
        )
        return ok, err

    ok, err = run_session("worker" if mode == "orchestrator" else "single",
                          "worker", worker_prompt)
    if ok and read_only:
        save_report(out_dir)
    if not ok or single:
        return finish(err)

    for r in (1, 2):
        rev_ok, rev_err, rev_text, is_clean, rev_usage = run_review(
            agy_bin=agy_bin,
            review_model=review_model,
            base=base,
            worker_prompt=worker_prompt,
            out_review_path=os.path.join(out_dir, f"review{r}.out"),
            lane=lane,
            environ=environ,
        )
        rounds = r
        add_session(sessions, "review", f"review{r}", review_model, rev_usage)
        if not rev_ok:
            return finish(rev_err)

        if is_clean:
            break

        fix_ok, fix_err = run_session(
            "fix", f"fix{r}", build_fix_prompt(branch, rev_text, worker_prompt)
        )
        if not fix_ok:
            return finish(fix_err)

    return finish()


def main(argv):
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("step", help="Step name (e.g. 25.33)")
    parser.add_argument("lane", help="Path to lane directory")
    parser.add_argument(
        "rest",
        nargs="+",
        metavar="branch prompt_file",
        help="Target branch name and path to the worker prompt file; with "
        "--read-only only the prompt file (there is no branch)",
    )
    parser.add_argument(
        "--model",
        default=DEFAULT_MODEL,
        help=f"Model for worker/fix sessions (default: {DEFAULT_MODEL})",
    )
    parser.add_argument(
        "--review-model",
        default=None,
        help="Model for review sessions (default: same as --model)",
    )
    parser.add_argument(
        "--out",
        default=None,
        help="Output directory (default: scratchpad/foreman/<step>)",
    )
    parser.add_argument(
        "--agy-bin",
        default="agy",
        help="agy binary path (default: agy)",
    )
    parser.add_argument(
        "--git-bin",
        default="git",
        help="git binary path (default: git)",
    )
    parser.add_argument(
        "--single",
        action="store_true",
        help="One worker session; no review or fix rounds",
    )
    parser.add_argument(
        "--read-only",
        action="store_true",
        help="With --single: agy plan mode, no branch setup, saves report.md",
    )
    parser.add_argument(
        "--backend",
        choices=("auto", "agy", "claude"),
        default="auto",
        help="Which CLI runs the job: agy (Gemini) or claude (the Claude Code "
        "CLI, single and read-only runs only); auto picks claude for a Claude "
        "model name (haiku, sonnet, opus, fable, claude-*) and agy otherwise",
    )
    parser.add_argument(
        "--effort",
        default=None,
        help="Effort level passed to the claude CLI (low, medium, high, xhigh, "
        "max); claude backend only",
    )
    parser.add_argument(
        "--claude-bin",
        default="claude",
        help="claude binary path (default: claude)",
    )
    parser.add_argument(
        "--claude-usage-cmd",
        default=None,
        help="Command that prints the Claude /usage panel and takes --cwd DIR "
        "(default: python3 -I claude_usage.py beside this file)",
    )
    parser.add_argument(
        "--parent",
        default=None,
        help="Step of the subagent delegating this run, recorded in the "
        "ledger row so its delegated tokens can be summed",
    )
    parser.add_argument(
        "--min-weekly-pct",
        type=int,
        default=DEFAULT_MIN_WEEKLY_PCT,
        help="Refuse to start when the weekly pool (Gemini; for the claude "
        "backend the Claude subscription's all-models weekly quota) has less "
        f"than this percent left; 0 skips the check (default: "
        f"{DEFAULT_MIN_WEEKLY_PCT})",
    )
    args = parser.parse_args(argv)
    backend = choose_backend(args.backend, args.model)
    if backend == "claude" and not args.single:
        parser.error("--backend claude requires --single (or a Claude model "
                     "with --single)")
    if args.effort and backend != "claude":
        parser.error("--effort needs the claude backend")
    if args.read_only and not args.single:
        parser.error("--read-only requires --single")
    if args.single and args.review_model:
        parser.error("--review-model has no effect with --single")
    if args.read_only:
        if len(args.rest) != 1:
            parser.error("--read-only takes no branch: step lane prompt_file")
        branch, prompt_file = None, args.rest[0]
    else:
        if len(args.rest) != 2:
            parser.error("expected branch and prompt_file after the lane")
        branch, prompt_file = args.rest

    return run_foreman(
        step=args.step,
        lane=args.lane,
        branch=branch,
        prompt_file=prompt_file,
        model=args.model,
        review_model=args.review_model,
        out_dir=args.out,
        agy_bin=args.agy_bin,
        git_bin=args.git_bin,
        single=args.single,
        read_only=args.read_only,
        parent=args.parent,
        min_weekly_pct=args.min_weekly_pct,
        backend=backend,
        effort=args.effort,
        claude_bin=args.claude_bin,
        claude_usage_cmd=(shlex.split(args.claude_usage_cmd)
                          if args.claude_usage_cmd else None),
    )


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
