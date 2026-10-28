#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create or message a persistent coordinator, not a bounded --single job.

Usage: foreman_session.py STATE_FILE MESSAGE [--lane DIR --model MODEL]
                          [--backend auto|agy|claude|opencode]

The first call needs lane and model. Later calls use the saved session,
directory and model. Ending a turn is waiting; no completion marker is used.

Three CLIs run a coordinator, one process per message, each resumed by the
ID its first turn reported (read before this was written):
  opencode: `opencode run --help`, --format json and --session.
  claude: `claude --help` (-p, -r/--resume SESSION_ID, --output-format
    stream-json) and https://code.claude.com/docs/en/cli-reference; the
    session_id is on the system/init event.
  agy: `agy --help` (--conversation resumes a conversation,
    --input-format stream-json with -p= runs one turn per stdin line) and
    docs/plan/notes/agy-long-sessions.md; the init event has conversation_id.
The state file records the backend, chosen from the model name as foreman.py
does (foreman.choose_backend) unless --backend names it; a state file without
a backend field is an opencode one.
"""

import argparse
import fcntl
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402
import foreman  # noqa: E402
import wake_orchestrator  # noqa: E402


BACKENDS = ("agy", "claude", "opencode")


def json_events(text):
    events = []
    for line in text.splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if isinstance(event, dict):
            events.append(event)
    return events


def turn(state_path, message, lane, model, opencode_bin, environ,
         run=subprocess.run, backend="auto", claude_bin="claude",
         agy_bin="agy"):
    """Serializes messages to one saved coordinator; returns the CLI status."""
    state_path = os.path.abspath(state_path)
    os.makedirs(os.path.dirname(state_path), exist_ok=True)
    # flock(2) serializes simultaneous worker completions without polling.
    with open(state_path + ".lock", "a", encoding="utf-8") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        return locked_turn(state_path, message, lane, model, opencode_bin,
                           environ, run, backend, claude_bin, agy_bin)


def locked_turn(state_path, message, lane, model, opencode_bin, environ, run,
                backend="auto", claude_bin="claude", agy_bin="agy"):
    try:
        with open(state_path, encoding="utf-8") as f:
            state = json.load(f)
    except FileNotFoundError:
        if not lane or not model:
            raise ValueError("new coordinator needs --lane and --model")
        state = {"lane": os.path.abspath(lane), "model": model,
                 "backend": foreman.choose_backend(backend, model)}
    # A state file from before F248 has no backend: it is an opencode one.
    backend = state.setdefault("backend", "opencode")
    if backend not in BACKENDS:
        raise ValueError(f"unknown backend {backend!r} in {state_path}")

    if backend == "opencode":
        refusal = foreman.paid_api_refusal(state["model"])
        if refusal:
            raise ValueError(refusal)
        env = foreman.opencode_env(
            environ, state["lane"],
            foreman.opencode_config(False, state["model"]),
            worker_scratch=True)
    else:
        env = foreman.worker_env(environ, state["lane"])
        env["PWD"] = state["lane"]

    pending_path = state_path + ".pending.jsonl"
    try:
        notices = wake_orchestrator.read_pending(pending_path)
    except (ValueError, OSError) as e:
        print(f"foreman_session: cannot read pending {pending_path}: {e}; "
              f"notice {message!r} not saved", file=sys.stderr)
        return 1
    # A caller can repeat a failed bootstrap with the same brief. Without a
    # saved session, that brief is still queued and has never been delivered.
    if "session" in state or not notices or notices[-1] != message:
        notices.append(message)
    try:
        wake_orchestrator.write_pending(pending_path, notices)
    except OSError as e:
        print(f"foreman_session: cannot write pending {pending_path}: {e}; "
              f"notice {message!r} not saved", file=sys.stderr)
        return 1

    def report_failure(error):
        print(f"foreman_session: {message!r}: {' '.join(error.split())}; "
              f"{len(notices)} notice(s) kept in {pending_path} "
              "for the next turn", file=sys.stderr)

    def command_and_input(prompt, session):
        # The first turn only learns the session ID: the real brief runs
        # after the ID is saved and in the environment, so the runs it starts
        # can name this session as their launcher. claude and agy read the
        # prompt as one stream-json line and exit when stdin closes after
        # the turn; foreman's own sessions write the same lines
        # (ClaudeSession.send, run_stream_session).
        if backend == "claude":
            # The permission setup of a foreman write job.
            cmd = foreman.claude_command(
                claude_bin, state["model"], None, False, resume=session)
            return cmd, json.dumps({"type": "user", "message": {
                "role": "user", "content": prompt}}) + "\n"
        if backend == "agy":
            return foreman.agy_command(
                agy_bin, state["model"], conversation=session), json.dumps({
                    "event": "user", "message": {"content": prompt}}) + "\n"
        return foreman.opencode_command(
            opencode_bin, state["model"], session), prompt

    def send(prompt, session=None):
        cmd, stdin = command_and_input(prompt, session)
        result = run(cmd, input=stdin, cwd=state["lane"], env=env,
                     capture_output=True, text=True)
        with open(state_path + ".turns.jsonl", "a", encoding="utf-8") as f:
            f.write(result.stdout)
            f.write(result.stderr or "")
        return result

    def session_of(events):
        return {"claude": foreman.claude_session_id,
                "agy": foreman.agy_conversation_id,
                "opencode": foreman.opencode_session_id}[backend](events)

    def failure_of(events):
        if backend == "opencode":
            failure = foreman.opencode_error(events)
            return failure[0] if failure else None
        return (foreman.claude_turn_error if backend == "claude"
                else foreman.agy_turn_error)(events)

    if "session" not in state:
        try:
            bootstrap = send("Do not call tools. Reply READY only.")
        except OSError as e:
            report_failure(f"coordinator bootstrap: {e}")
            return 1
        events = json_events(bootstrap.stdout)
        session = session_of(events)
        if not session:
            error = ("coordinator bootstrap returned no session ID: "
                     f"{bootstrap.stdout} {bootstrap.stderr or ''}")
            report_failure(error)
            raise ValueError(error)
        if bootstrap.returncode or failure_of(events):
            report_failure(
                f"coordinator bootstrap exited {bootstrap.returncode}: "
                f"{bootstrap.stdout} {bootstrap.stderr or ''}")
            return bootstrap.returncode or 1
        state["session"] = session
        dashboard_lanes.write_atomic(state_path, json.dumps(state) + "\n")

    env["DCFS_DISPATCHER"] = f"{backend} {state['session']}"
    env["DCFS_DISPATCHER_STATE"] = state_path
    try:
        result = send("\n".join(notices), state["session"])
        error = failure_of(json_events(result.stdout))
        if result.returncode:
            error = (f"{backend} exited {result.returncode}: "
                     f"{result.stderr or ''} {result.stdout}")
    except OSError as e:
        error = str(e)
    if error:
        report_failure(error)
        return 1
    wake_orchestrator.write_pending(pending_path, [])
    return 0


def main(argv, environ=os.environ):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("state_file")
    parser.add_argument("message")
    parser.add_argument("--lane")
    parser.add_argument("--model")
    parser.add_argument(
        "--backend", choices=("auto",) + BACKENDS, default="auto",
        help="the CLI of a new coordinator; auto picks it from the model "
        "name as foreman.py does")
    parser.add_argument("--opencode-bin", default="opencode")
    parser.add_argument("--claude-bin", default="claude")
    parser.add_argument("--agy-bin", default="agy")
    args = parser.parse_args(argv)
    try:
        return turn(args.state_file, args.message, args.lane, args.model,
                    args.opencode_bin, environ, backend=args.backend,
                    claude_bin=args.claude_bin, agy_bin=args.agy_bin)
    except (OSError, ValueError) as e:
        print(f"foreman_session: {args.message!r}: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
