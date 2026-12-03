# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Main's inbox (F972): queue a message for Main's session and return.

Main 657: "do as foremen's inboxes already do". A message is queued in
DIRECTORY/main.inbox/ (inbox.py), DIRECTORY being the wake log's,
~/.cache/dcfs; the link is the delivery, and the call returns. If no drainer
holds DIRECTORY/main.lock, the call starts one first: wake_orchestrator.py
--drain-fd FD --log LOG, detached and never waited on, which sends the
queued messages through the switch file's route (wake_orchestrator.drain).
A call without a message is a sweep: it starts a drainer if messages wait.
tell.py Main, wake_orchestrator.py on the switch route and the refresh's
sweep-deferred (dashboard_lanes.py) come through here. The model is
formal/main_inbox.tla. This module imports neither tell.py nor
wake_orchestrator.py, so each of them can import it.
"""

import os
import subprocess
import sys

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import inbox  # noqa: E402
import liveness_scan  # noqa: E402

# The wake log's name in DIRECTORY (wake_orchestrator.DEFAULT_LOG).
LOG_NAME = "wake-orchestrator.log"
# The variables the drainer starts without: those that name a foreman's own
# session, so the switch file names the route, and the sender's own
# (inbox.SENDER_ONLY: its scan, job, reservation and origins).
SENDER_ENV = ("DCFS_DISPATCHER", "DCFS_DISPATCHER_STATE") + inbox.SENDER_ONLY


def paths(directory):
    """The files of Main's inbox in `directory`."""
    return inbox.Paths(os.path.join(directory, inbox.MAIN))


def waiting(directory):
    """Whether a message waits in Main's inbox in `directory`."""
    return inbox.waiting(paths(directory))


def drainer_command():
    """wake_orchestrator.py beside this file run with python3 -I, main's
    copy when it has one: fleet services run main's code (russ,
    2026-11-07), not that of the lane whose tell.py started them
    (foreman_session.main_script does the same)."""
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "wake_orchestrator.py")
    script = liveness_scan.main_copy(here)
    return [sys.executable, "-I",
            script if os.path.isfile(script) else here]


def send(message, directory, environ, command=None, popen=subprocess.Popen,
         stderr=None, log=None):
    """Queues `message` in Main's inbox in `directory` (None: a sweep,
    which queues nothing), then starts a drainer when messages wait and no
    drainer holds the lock: `command` (drainer_command when None) with
    --drain-fd and --log `log` (DIRECTORY/LOG_NAME when None), detached and
    never waited on, its output appended to DIRECTORY/main.drain.log.
    Raises OSError or ValueError when the message cannot be queued. A
    drainer that cannot start, or whose log cannot be opened, is said on
    `stderr`; the message stays queued for the next call or sweep."""
    files = paths(directory)
    if message is not None:
        inbox.link(files, message.encode("utf-8", "surrogateescape"))
    if not inbox.waiting(files):
        return
    lock = inbox.try_lock(files)
    if lock is None:
        # The holder lists the inbox again before it exits.
        return
    try:
        drain_log = os.open(files.drain_log,
                            os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o600)
        try:
            # pass_fds keeps the lock open in the drainer, which then holds
            # the flock (it belongs to the open file description, man 2
            # flock), and start_new_session calls setsid() in it (the
            # subprocess docs, "Popen Constructor"). Its output goes to
            # main.drain.log, as a foreman drainer's goes to STATE.drain.log
            # (foreman_session.start_drainer), not to the caller's: a caller
            # that reads this call's output to its end does not wait for the
            # drain, and a drainer that fails to start its work leaves a
            # trace.
            popen(list(command or drainer_command())
                  + ["--drain-fd", str(lock),
                     "--log", log or os.path.join(directory, LOG_NAME)],
                  stdin=subprocess.DEVNULL, stdout=drain_log,
                  stderr=drain_log, pass_fds=(lock,),
                  start_new_session=True,
                  env={k: v for k, v in environ.items()
                       if k not in SENDER_ENV})
        finally:
            os.close(drain_log)
    except OSError as e:
        print(f"main_inbox: queued for Main, but no drainer started: {e}; "
              "the next message or sweep starts one",
              file=stderr or sys.stderr)
    finally:
        os.close(lock)
