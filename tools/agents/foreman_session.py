#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create or message a persistent coordinator, not a bounded --single job.

Usage: foreman_session.py STATE_FILE MESSAGE [--lane DIR --model MODEL]

The first call needs lane and model. Later calls use the saved session,
directory and model. Ending a turn is waiting; no completion marker is used.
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


def turn(state_path, message, lane, model, opencode_bin, environ,
         run=subprocess.run):
    """Serializes messages to one saved coordinator; returns the CLI status."""
    state_path = os.path.abspath(state_path)
    os.makedirs(os.path.dirname(state_path), exist_ok=True)
    # flock(2) serializes simultaneous worker completions without polling.
    with open(state_path + ".lock", "a", encoding="utf-8") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        return locked_turn(state_path, message, lane, model, opencode_bin,
                           environ, run)


def locked_turn(state_path, message, lane, model, opencode_bin, environ, run):
    try:
        with open(state_path, encoding="utf-8") as f:
            state = json.load(f)
    except FileNotFoundError:
        if not lane or not model:
            raise ValueError("new coordinator needs --lane and --model")
        state = {"lane": os.path.abspath(lane), "model": model}

    refusal = foreman.paid_api_refusal(state["model"])
    if refusal:
        raise ValueError(refusal)
    env = foreman.opencode_env(
        environ, state["lane"],
        foreman.opencode_config(False, state["model"]), worker_scratch=True)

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

    def send(prompt, session=None):
        # `opencode run --help` (2.1.2): JSON events identify the session;
        # --session resumes it. The first turn only learns the session ID:
        # the real brief runs after the ID is saved and in the environment,
        # so the runs it starts can name this session as their launcher.
        result = run(
            foreman.opencode_command(opencode_bin, state["model"], session),
            input=prompt, cwd=state["lane"], env=env,
            capture_output=True, text=True)
        with open(state_path + ".turns.jsonl", "a", encoding="utf-8") as f:
            f.write(result.stdout)
            f.write(result.stderr or "")
        return result

    if "session" not in state:
        try:
            bootstrap = send("Do not call tools. Reply READY only.")
        except OSError as e:
            report_failure(f"coordinator bootstrap: {e}")
            return 1
        events = []
        for line in bootstrap.stdout.splitlines():
            try:
                events.append(json.loads(line))
            except ValueError:
                continue
        session = foreman.opencode_session_id(events)
        if not session:
            error = ("coordinator bootstrap returned no session ID: "
                     f"{bootstrap.stdout} {bootstrap.stderr or ''}")
            report_failure(error)
            raise ValueError(error)
        failure = foreman.opencode_error(events)
        if bootstrap.returncode or failure:
            report_failure(
                f"coordinator bootstrap exited {bootstrap.returncode}: "
                f"{bootstrap.stdout} {bootstrap.stderr or ''}")
            return bootstrap.returncode or 1
        state["session"] = session
        dashboard_lanes.write_atomic(state_path, json.dumps(state) + "\n")

    env["DCFS_DISPATCHER"] = "opencode " + state["session"]
    env["DCFS_DISPATCHER_STATE"] = state_path
    try:
        result = send("\n".join(notices), state["session"])
        events = []
        for line in result.stdout.splitlines():
            try:
                events.append(json.loads(line))
            except ValueError:
                continue
        failure = foreman.opencode_error(events)
        error = failure[0] if failure else None
        if result.returncode:
            error = (f"opencode exited {result.returncode}: "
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
    parser.add_argument("--opencode-bin", default="opencode")
    args = parser.parse_args(argv)
    try:
        return turn(args.state_file, args.message, args.lane, args.model,
                    args.opencode_bin, environ)
    except (OSError, ValueError) as e:
        print(f"foreman_session: {args.message!r}: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
