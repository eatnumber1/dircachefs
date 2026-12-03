#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Set up a lane for an agent: main fetched, the step branch checked out.

    bazel run //tools/agents:setup_lane -- --lane N --branch BRANCH

It fetches main from the main checkout (DCFS_MAIN_REPO, default
~/Sources/dircachefs) into the lane clone, runs `checkout -B BRANCH
FETCH_HEAD` and checks that the lane has its user.bazelrc, which is
gitignored and so survives the checkout.

It refuses, and changes nothing, when the lane has uncommitted or untracked
files, or when something is working in it: two dispatchers once used one lane
on 2026-10-23. "Working in it" is an agent the dashboard has recorded on the
lane (running.json), or a process whose working directory is inside the lane.
This process, its ancestors (a `bazel run` started from the lane) and the
lane's own Bazel server, which AGENTS.md says stays running, do not count.
Exit status 1 names the refusal on stderr.
"""

import argparse
import os
import sys

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402
import merge_lane  # noqa: E402

Refusal = merge_lane.Refusal
USER_BAZELRC = "user.bazelrc"
# The process title of a Bazel server: bazel(WORKSPACE-NAME), set by the
# client when it starts the server.
BAZEL_SERVER = "bazel("
# What reading /proc/PID/NAME raises for a process that is gone: ENOENT
# (readlink(2)), and ESRCH, which Python raises as ProcessLookupError (the
# built-in exceptions in the Python docs). The kernel gives ESRCH only for the
# file reads (proc_pid_cmdline_read, fs/proc/base.c, Linux v7.3-rc7: `if (!tsk)
# return -ESRCH`); for the cwd link it gives ENOENT (call_proc_get_link, same
# file). For an entry of another user readlink raises EACCES (seen on
# /proc/1/cwd). Both a gone process and another user's are not ours, so the
# scan skips them; any other error is a fault.
GONE = (FileNotFoundError, ProcessLookupError)
NOT_OURS = (FileNotFoundError, PermissionError)


def read_proc(env, pid, name):
    """The text of /proc/PID/NAME; None if the process is gone."""
    try:
        with open(os.path.join(env.proc_root, str(pid), name), "rb") as f:
            return f.read().decode(errors="replace")
    except GONE:
        return None


def parent_of(env, pid):
    stat = read_proc(env, pid, "stat")
    if stat is None:
        return None
    # The command name is in parentheses and may hold spaces and parentheses
    # itself; the fields after its last parenthesis are state, then parent.
    return int(stat.rpartition(")")[2].split()[1])


def self_and_ancestors(env):
    pids = set()
    pid = os.getpid()
    while pid and pid not in pids:
        pids.add(pid)
        pid = parent_of(env, pid)
    return pids


def recorded_agents(env, lane_dir):
    """Descriptions of the agents the dashboard has recorded on the lane."""
    lane = os.path.basename(lane_dir)
    return [
        "%s (recorded by the dashboard)" % record.get("subagent_type", "agent")
        for record in dashboard_lanes.load_json(
            env.path("running.json"), {}).values()
        if record.get("lane") == lane
    ]


def working_in(env, lane_dir):
    """Descriptions of what works in the lane: agents, then processes."""
    found = recorded_agents(env, lane_dir)
    ignored = self_and_ancestors(env)
    root = os.path.realpath(lane_dir)
    for entry in sorted(os.listdir(env.proc_root)):
        if not entry.isdigit() or int(entry) in ignored:
            continue
        try:
            cwd = os.path.realpath(os.readlink(
                os.path.join(env.proc_root, entry, "cwd")))
        except NOT_OURS:
            continue
        cmdline = read_proc(env, entry, "cmdline") or ""
        argv = cmdline.rstrip("\0").split("\0")
        if (cwd == root or cwd.startswith(root + os.sep)) and not (
                argv[0].startswith(BAZEL_SERVER)):
            found.append("pid %s (%s)" % (entry, " ".join(argv)))
    return found


def setup_lane(env, lane, branch):
    """Checks out BRANCH at main's tip in lane-LANE; returns the report line."""
    lane_name = "lane-" + lane
    lane_dir = os.path.join(env.lanes_root, lane_name)
    if not os.path.isdir(lane_dir):
        raise Refusal("no %s at %s" % (lane_name, lane_dir))
    if not os.path.exists(os.path.join(lane_dir, USER_BAZELRC)):
        raise Refusal("%s has no %s: copy it from the main checkout"
                      % (lane_name, USER_BAZELRC))
    if merge_lane.git(lane_dir, "status", "--porcelain"):
        raise Refusal("%s has uncommitted or untracked files" % lane_name)
    busy = working_in(env, lane_dir)
    if busy:
        raise Refusal("something is working in %s: %s"
                      % (lane_name, "; ".join(busy)))

    merge_lane.git(lane_dir, "fetch", "--quiet", env.main_repo, "main")
    merge_lane.git(lane_dir, "checkout", "--quiet", "-B", branch, "FETCH_HEAD")
    merge_lane.git(lane_dir, "config", "--local", "core.hooksPath",
                   "tools/githooks")
    tip = merge_lane.git(lane_dir, "rev-parse", "--short=8", "HEAD")
    return "%s is on %s at main's %s" % (lane_name, branch, tip)


def main(argv, env=None, stdout=sys.stdout, stderr=sys.stderr):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lane", required=True, help="the lane's number")
    parser.add_argument("--branch", required=True, help="the step branch")
    args = parser.parse_args(argv)
    env = env or dashboard_lanes.Env.from_environ(os.environ)
    try:
        stdout.write(setup_lane(env, args.lane, args.branch) + "\n")
    except Refusal as refusal:
        stderr.write("setup_lane: %s\n" % refusal)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
