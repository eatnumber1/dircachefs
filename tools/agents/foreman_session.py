#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create or message a persistent coordinator, not a bounded --single job.

Usage: foreman_session.py [--deciding] STATE_FILE [MESSAGE]
                          [--lane DIR --model MODEL]
                          [--backend auto|agy|claude|opencode]

The first call needs lane and model. Later calls use the saved session,
directory and model. Ending a turn is waiting; no completion marker is used.

Before a turn starts, the drainer asks admission.py (F531) whether the
coordinator's pool admits it: `check --model M --priority 3 --coordinator
NAME`, M being `claude` for a Claude coordinator and NAME its roster name
(its class is a fallback priority rank, admission.py), with `--deciding`
when a message of the batch is deciding (is_deciding): it starts with
"[deciding] " (a call with `--deciding` puts it there), or its first
non-blank line starts, in any case, with one of DECIDING_FORMS (what the
foremen send to ask for a land or a review), after an optional "Name
(role): ", or has the word GATE there; or the coordinator is deciding by role
(config/coordinator_roles.toml). A refused batch stays queued; the drainer
writes STATE.deferred (the reason and the time), reports it once in
STATE.drain.log and ends. The next ask is a new message or a sweep (a call
with no message), which `dashboard_lanes.py sweep-deferred` makes after each
refresh. An admission that cannot answer refuses too. DCFS_ADMISSION_CMD
overrides DEFAULT_ADMISSION, the command that is run.

A call queues MESSAGE in the coordinator's inbox and returns: its exit status
says only whether the message is durably queued. A detached drainer runs the
coordinator's turns, one CLI process per turn with every message waiting, and
reports a turn that fails in STATE.drain.log. A message that lands during a
claude turn is written to that CLI's stdin (LiveFeed, F534). A call without
a message is a sweep: it starts a drainer if messages wait and none runs. The
design is the model formal/foreman_inbox.tla
(formal/README-foreman-inbox.md). The files of
a coordinator STATE:
  STATE              lane, model, backend and, after the first turn, session
  STATE.inbox/       the messages, named by a 20-digit counter
  STATE.seq          the counter; STATE.seq.lock, the senders' flock on it
  STATE.lock         the session lock, flock(2), held by the drainer
  STATE.turn         the turn lock, fcntl(2), held by the running CLI
  STATE.mark         the names of the messages a turn is reading
  STATE.turns.jsonl  the CLIs' output; STATE.drain.log, the drainers'
  STATE.pending.jsonl  notices of the version before the inbox, read first

A coordinator whose session russ talks to live is marked in STATE with
`"mode": "interactive"` (F520, stage 1): it gets no headless turn, a send
to it exits 3 (nothing reads its inbox) and messages queued before the
mark stay queued; the check precedes the queueing, so a mark that lands
between the two is a race and that message stays queued. Mark by hand
so that no turn writes the session at the same time: write STATE
atomically (a temporary file, then `mv`); start
the live session only when no `--drain-fd` process holds STATE.lock. A
drainer whose CLI holds a wakeup (`ScheduleWakeup`, `CronCreate`) keeps
that lock for as long as the CLI lives, so end the CLI first: F_GETLK on
STATE.turn names the CLI's pid; kill it, and the drainer ends. To go
headless again, close the live session first, remove the mark, then run a
sweep; the messages that linked while the session was live wait for the
next link or sweep (a sweep that finds the lock held leaves them). A
sender running a copy from before F520 ignores the mark.

Three CLIs run a coordinator, one process per turn, each resumed by the ID
its first turn reported:
  opencode: `opencode run --help`, --format json and --session.
  claude: `claude --help` (-p, -r/--resume SESSION_ID, --output-format
    stream-json, --replay-user-messages, --autocompact) and
    https://code.claude.com/docs/en/cli-reference; the session_id is on the
    system/init event.
  agy: `agy --help` (--conversation resumes a conversation,
    --input-format stream-json with -p= runs one turn per stdin line) and
    docs/plan/notes/agy-long-sessions.md; the init event has conversation_id.
The state file records the backend, chosen from the model name as foreman.py
does (foreman.choose_backend) unless --backend names it; a state file without
a backend field is an opencode one.
"""

import argparse
import ctypes
import datetime
import errno
import fcntl
import json
import os
import re
import select
import shlex
import signal
import subprocess
import sys
import tempfile
import threading
import time
import tomllib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import admission  # noqa: E402
import admission_policy  # noqa: E402
import dashboard_lanes  # noqa: E402
import foreman  # noqa: E402
import inbox  # noqa: E402
import liveness_scan  # noqa: E402
import priority_class  # noqa: E402
import tell  # noqa: E402
import wake_orchestrator  # noqa: E402


BACKENDS = ("agy", "claude", "opencode")

# A message's name (inbox.py).
NAME = inbox.NAME
# The key of the notices of STATE.pending.jsonl in the mark and a batch.
LEGACY = "pending"
# The first line of a deciding message; the coordinator reads it as text.
DECIDING = "[deciding] "
# The case-insensitive prefixes of the first non-blank line of a request for a
# land or a review, which the foremen send by hand: a message with one is
# deciding like one that starts with DECIDING (russ's ruling that verdict and
# land traffic is deciding; Lamport, msg 183, listed the forms). Only that
# line counts, so a report that mentions them further down is not deciding.
DECIDING_FORMS = ("gate:", "ready for", "review request:", "land request:",
                  "land order:")
# A message may start with "Name (role): " before its form (Main, msg 225:
# "Hoare (tests): GATE for the rows-only branch").
SENDER_PREFIX = re.compile(r"^[A-Za-z][A-Za-z-]*(?: \([^)]*\))?:\s*")
# "GATE" as a word, in capitals, anywhere in the first line.
GATE_WORD = re.compile(r"\bGATE\b")
# The coordinators that are deciding by role, and where: a coordinator named
# there asks as deciding (Main, 2026-11-09). Admission has no burn check since
# F941; --deciding only lifts the provider's @non-deciding mark
# (admission.mark_refusal).
DEFAULT_ROLES = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "config",
    "coordinator_roles.toml")
DEFAULT_EFFORTS = tell.DEFAULT_EFFORTS
# How long a coordinator that admission let start after a cold gap is warm:
# Anthropic's 1-hour ephemeral cache ("Anthropic also offers a 1-hour cache
# duration", platform.claude.com/docs/en/build-with-claude/prompt-caching,
# read 2026-11-09), less a margin of five minutes. The cache cannot signal its
# expiry, so the bound is named; the transcripts check it (docs/plan/notes/
# cache-gaps-2026-11-09.md: 1-2% of tokens written under an hour, 92% over).
LEASE_SECONDS = 55 * 60
UNKNOWN_COORDINATOR = tell.UNKNOWN_COORDINATOR
# The command that judges a turn; DCFS_ADMISSION_CMD overrides it.
DEFAULT_ADMISSION = shlex.join([
    sys.executable, "-I",
    os.path.join(os.path.dirname(os.path.abspath(__file__)), "admission.py")])
# A bound on the one call into admission, not a delay: a call that runs this
# long is stuck and is no answer. The same bound as foreman's wait for
# admission.py (EXTERNAL_TIMEOUT_S, 90 s, russ 2026-11-05, F485).
ADMISSION_SECONDS = foreman.EXTERNAL_TIMEOUT_S
BOOTSTRAP = "Do not call tools. Reply READY only."
# What a turn is told of a message whose name the old mark held (answer 6).
MAY_REPEAT = ("may repeat one you already read; if you acted on it, do not "
              "act again")
# foreman-6..11 coordinator turns (~/.cache/dcfs/foreman-N.session.json.turns.
# jsonl `result` events: (cache_read+cache_creation)/num_turns per turn) have a
# median context of 425k-663k tokens per API call and a p90 of 780k-900k
# (foreman-10 median 173k), so each wake re-reads that much; a 300k window cuts
# the median coordinator's re-read about in half and the p90 about threefold;
# compaction cost is one summary call; coordinators keep their state in their
# handoff files and the repo (docs/plan/notes/
# foreman-session-design-2026-11-01.md, 'Evidence').
COORDINATOR_AUTO_COMPACT_WINDOW_TOKENS = 300_000
# The cross-session tools a claude coordinator needs to reach "Dircachefs
# Main" (F391): SendMessage sends a message to a named session (its
# tool_input.to), ListAgents lists the peers, and ToolSearch loads
# SendMessage's schema, which the CLI defers until the tool is selected
# (measured 2026-11-01: a headless `claude -p` with these three allowed saw
# "Dircachefs Main" in ListAgents). `claude --help`: --allowedTools is "a
# comma or space-separated list of tool names to allow"; repeating the flag
# is not documented to accumulate, so Turn.command passes one value.
CLAUDE_CROSS_SESSION_TOOLS = ("SendMessage", "ListAgents", "ToolSearch")
# include/uapi/linux/prctl.h (~/Sources/linux, v6.8).
PR_SET_PDEATHSIG = 1
# A name linked into a directory (linkat) is IN_CREATE, one renamed in
# IN_MOVED_TO; IN_CLOEXEC is O_CLOEXEC:
# include/uapi/linux/inotify.h:37-38,72 (Linux v6.8, IN_MOVED_TO, IN_CREATE,
# IN_CLOEXEC). man 7 inotify: "a buffer of size sizeof(struct inotify_event) +
# NAME_MAX + 1 will be sufficient to read at least one event".
IN_MOVED_TO = 0x00000080
IN_CREATE = 0x00000100
IN_CLOEXEC = os.O_CLOEXEC
INOTIFY_READ_SIZE = 16 + 255 + 1
# man 3 dlopen: a NULL filename's handle searches "the main program, followed
# by all shared objects loaded at program startup", the C library among them;
# use_errno keeps errno (the ctypes docs, "Loading shared libraries").
LIBC = ctypes.CDLL(None, use_errno=True)


def read_event(backend):
    """Whether an output event of `backend` comes after the CLI took its
    prompt: the read, which the ack follows (README, answer 2). opencode's
    documentation names no such event (README, "Open points"): its read is
    the turn's successful end (Turn.read)."""
    return {
        # The user message re-emitted by --replay-user-messages ("Re-emit
        # user messages from stdin back on stdout for acknowledgment",
        # `claude --help`); a tool result, also a user message, comes later.
        "claude": lambda event: event.get("type") == "user",
        # The user_input step (docs/plan/notes/agy-long-sessions.md, 2).
        "agy": lambda event: (event.get("event") == "step_update" and (
            event.get("step_update") or {}).get("step_type") == "user_input"),
        "opencode": lambda event: False,
    }[backend]


class Files(inbox.Paths):
    """The paths the module docstring lists, made absolute: the CLI runs in
    the lane and finds STATE through DCFS_DISPATCHER_STATE. The inbox, the
    counter, the lock and the drain log are inbox.Paths', shared with Main's
    inbox."""

    def __init__(self, state):
        super().__init__(state)
        self.state = os.path.abspath(state)
        self.directory = os.path.dirname(self.state)
        self.turn = self.state + ".turn"
        self.mark = self.state + ".mark"
        self.turns = self.state + ".turns.jsonl"
        self.pending = self.state + ".pending.jsonl"
        self.deferred = self.state + ".deferred"
        self.lease = self.state + ".lease"
        self.spend = self.state + ".spend.jsonl"


# The inbox's helpers are inbox.py's, shared with Main's inbox.
fsync_directory = inbox.fsync_directory
write_durably = inbox.write_durably
read_counter = inbox.read_counter


def configure(files, lane, model, backend):
    """Returns the coordinator's state, saving a new one's; raises
    ValueError for a call that cannot be queued."""
    try:
        with open(files.state, encoding="utf-8") as f:
            state = json.load(f)
    except FileNotFoundError:
        if not lane or not model:
            raise ValueError("new coordinator needs --lane and --model")
        state = {"lane": os.path.abspath(lane), "model": model,
                 "backend": foreman.choose_backend(backend or "auto", model)}
        check(files, state, backend)
        return create_state(files, state)
    check(files, state, backend)
    return state


def check(files, state, backend):
    # A state file from before the backend field has no backend: it is an
    # opencode one.
    saved = state.setdefault("backend", "opencode")
    if backend not in (None, "auto") and backend != saved:
        raise ValueError(f"--backend {backend} conflicts with the {saved} "
                         f"coordinator saved in {files.state}")
    if saved not in BACKENDS:
        raise ValueError(f"unknown backend {saved!r} in {files.state}")
    if saved == "opencode":
        refusal = foreman.paid_api_refusal(state["model"])
        if refusal:
            raise ValueError(refusal)
        if (foreman.provider_of(state["model"]).strip().lower()
                == foreman.CLOUDFLARE_PROVIDER):
            raise ValueError(
                "Workers AI is metered per job by foreman.py "
                "(cloudflare_refusal); a coordinator's turns never read the "
                "meter, so it is not a coordinator model")


def create_state(files, state):
    """Publishes a new coordinator's state whole: a temporary file, fsynced
    and linked to the name, which link(2) never replaces. A link that meets
    the name finds the state another first call published; that one is
    used."""
    os.makedirs(files.directory, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=files.directory)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(json.dumps(state) + "\n")
            f.flush()
            os.fsync(f.fileno())
        try:
            os.link(tmp, files.state)
        except FileExistsError:
            with open(files.state, encoding="utf-8") as f:
                return json.load(f)
        fsync_directory(files.directory)
        return state
    finally:
        os.unlink(tmp)


# The extended attribute of an inbox file that names the coordinator that
# sent it (user.* attributes, man 7 xattr), set before the file is linked:
# the transport records who sent a message, as the text cannot say (Main,
# 2026-11-10, msg 302). A message without it has no recorded sender.
SENDER_ATTR = "user.dcfs.sender"
CLAIMS_ATTR = admission_policy.CLAIMS_ATTR
# The cost measurements the dashboard refresh writes (admission.py measure,
# F949); admission expands the ~ in the HOME it is given.
COST_MEASUREMENTS = foreman.COST_MEASUREMENTS


def recorded_sender(path):
    """The lower-case coordinator name recorded on the inbox file at `path`
    when it was queued, or None (none recorded, or a file system without
    user attributes)."""
    # Any read error is no sender, not only a missing attribute: inheriting
    # nothing is the safe answer, and a sender that cannot be read must not
    # stop the turn.
    try:
        return os.getxattr(path, SENDER_ATTR).decode("utf-8").lower() or None
    except (OSError, UnicodeDecodeError):
        return None


# The sending turn's reservation and, for a run's end, the run's job: the
# links chain funding attributes coordinator turns along (Main 393).
SENDER_TURN_ATTR = "user.dcfs.sender_turn"
JOB_ATTR = "user.dcfs.job"


def _attribute(path, name):
    try:
        return os.getxattr(path, name).decode("utf-8") or None
    except (OSError, UnicodeDecodeError):
        return None


def _record(fd, name, value, what):
    """Records `value` on the open file `fd` as the attribute `name`. A file
    system without user attributes records none, which inherits nothing;
    any other error is named on stderr as `what`, since a message that loses
    its sender, origin or claims is the fault these attributes fix."""
    try:
        os.setxattr(fd, name, value.encode("utf-8"))
    except OSError as e:
        if e.errno not in (errno.ENOTSUP, errno.EOPNOTSUPP):
            print(f"foreman_session: {what} not recorded on the message: {e}",
                  file=sys.stderr)


def turn_origins(files, names):
    """Per message of a batch, the sender, sending turn and job recorded on
    it when it was queued (None where none was recorded)."""
    origins = []
    for name in names:
        path = os.path.join(files.inbox, name)
        origins.append({"sender": recorded_sender(path),
                        "turn": _attribute(path, SENDER_TURN_ATTR),
                        "job": _attribute(path, JOB_ATTR)})
    return origins


def sender_of_environment(environ):
    """The registered session's execution coordinator, including inheritance.

    foreman.run_coordinator is the identity already used for worker admission
    and cost attribution. The turn environment keeps it after acknowledgment
    deletes the source inbox and mark; message text never supplies it.
    """
    state = environ.get("DCFS_DISPATCHER_STATE")
    if not state or coordinator_name(state) is None:
        return None
    return foreman.run_coordinator(environ)


def queue(files, message, deciding=False, sender=None, claims=None,
          origin=None):
    """Makes `message` a file of the inbox under the next name (the model's
    Begin, SeqLock, Claim, Store and Link); returns the name. A deciding
    message (a land order, a verdict, Main's) starts with DECIDING. `sender`,
    the sending coordinator's name, is recorded on the file (SENDER_ATTR);
    so are `claims`, the work claims the message donates (CLAIMS_ATTR), and,
    from `origin`, the sender's environment, its turn (SENDER_TURN_ATTR) and
    job (JOB_ATTR), which place the message in admission_chain's dispatch
    tree. A file system that keeps no user attributes records none (an error
    other than that is named on stderr)."""
    if deciding:
        message = DECIDING + message
    work_claims = admission_policy.claims(claims)

    def record(unnamed):
        for attribute, value, what in (
                (SENDER_ATTR, sender and sender.lower(), f"sender {sender!r}"),
                (SENDER_TURN_ATTR, (origin or {}).get("DCFS_TURN_RESERVATION"),
                 "DCFS_TURN_RESERVATION"),
                (JOB_ATTR, (origin or {}).get("DCFS_JOB"), "DCFS_JOB"),
                (CLAIMS_ATTR, work_claims and json.dumps(work_claims),
                 "work claims")):
            if value:
                _record(unnamed, attribute, value, what)
    return inbox.link(
        files, message.encode("utf-8", "surrogateescape"), record)


# The session lock (inbox.py): its descriptor, or None while a drainer (or a
# send about to start one) holds it.
try_lock = inbox.try_lock


def waiting(files):
    """Whether a message waits that a drainer can read: a message of the
    inbox or a notice of STATE.pending.jsonl. A stray file of the inbox or
    a pending file that cannot be read is no message: a drainer would only
    report it again."""
    if inbox.waiting(files):
        return True
    try:
        return bool(wake_orchestrator.read_pending(files.pending))
    except (ValueError, OSError):
        return False


def interactive(files):
    """Whether the state file marks the session interactive: a live session
    of russ's, to which no drainer starts a headless turn (a second writer).
    Its messages stay queued. A state file that cannot be read, or that is
    not a JSON object (`AttributeError`), is not interactive here: that is
    safe because run_batch reads the state again before any turn and fails
    on it, so unreadable state alone starts no turn. Reading it as
    interactive would leave messages queued with no log line."""
    try:
        with open(files.state, encoding="utf-8") as f:
            return json.load(f).get("mode") == "interactive"
    except (OSError, ValueError, AttributeError):
        return False


# The file this code was loaded from, a name so that a test can stand
# another file in its place.
SCRIPT = os.path.realpath(__file__)
# The identity of the code this process loaded (liveness_scan.code_identity),
# taken at load: a change of the files afterwards is a change to reload.
CODE = liveness_scan.code_identity(SCRIPT)


def main_script(script):
    """The copy of `script` in the main checkout, or `script` itself when it
    is not in a lane or main has no such file. Fleet services run main's
    code (russ, 2026-11-07), not the code of the lane that started them; one
    function finds main's copy for this file and for the liveness scan
    (liveness_scan.main_copy)."""
    main = liveness_scan.main_copy(script)
    return main if os.path.isfile(main) else script


def drainer_argv(script, files, lock, bins):
    """The command line of the drainer that holds `lock`: the start and the
    reload build it alike, so a reloaded drainer runs the same CLIs."""
    return [sys.executable, "-I", script, files.state, "--drain-fd",
            str(lock), "--opencode-bin", bins["opencode"],
            "--claude-bin", bins["claude"], "--agy-bin", bins["agy"]]


def kick(files, environ, bins):
    """Tries the session lock while messages wait and, holding it, starts a
    drainer (the model's Try and Spawn, and its RedriveStep); returns the
    drainer, or None when no message waits, the session is interactive
    (F520) or a holder will read them."""
    if not waiting(files) or interactive(files):
        return None
    lock = try_lock(files)
    if lock is None:
        return None
    try:
        return start_drainer(files, lock, environ, bins)
    finally:
        # The drainer holds the lock now: a flock belongs to the open file
        # description, which pass_fds shares with it (man 2 flock).
        os.close(lock)


def start_drainer(files, lock, environ, bins):
    """Starts the detached drainer with the lock's descriptor alone.

    pass_fds keeps `lock` open in the drainer (which forces close_fds), and
    start_new_session calls setsid() in it (the subprocess docs, "Popen
    Constructor"). Its output goes to STATE.drain.log, not to the caller's:
    a caller that reads this call's output to its end does not wait for the
    drain.
    """
    log = os.open(files.drain_log,
                  os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o600)
    try:
        return subprocess.Popen(
            drainer_argv(main_script(SCRIPT), files, lock, bins),
            stdin=subprocess.DEVNULL, stdout=log, stderr=log,
            pass_fds=(lock,), start_new_session=True,
            # A drainer that kept liveness_scan.SUPPRESS would not scan;
            # the sender's job, reservation and origins are its own, not the
            # drainer's (inbox.SENDER_ONLY).
            env={k: v for k, v in environ.items()
                 if k not in inbox.SENDER_ONLY})
    finally:
        os.close(log)


def listing(files, reported):
    """The names of the inbox's messages that may be read now, in order
    (inbox.listing); a stray file is reported once."""
    return inbox.listing(files, lambda entry: report(
        f"{entry!r} in {files.inbox} is no message name; ignored", reported))


def report(text, reported=None):
    """A line of the drain log (the drainer's standard error). With
    `reported`, the texts this drainer has reported, a text is reported
    once: a stray file or an unreadable pending file is met again at each
    listing."""
    text = " ".join(text.split())
    if reported is not None:
        if text in reported:
            return
        reported.add(text)
    print(f"foreman_session: {text}", file=sys.stderr, flush=True)


def read_legacy(files, reported):
    """The notices of STATE.pending.jsonl, which the version before the inbox
    wrote, or None. One the drainer cannot read is reported and left."""
    try:
        return wake_orchestrator.read_pending(files.pending) or None
    except (ValueError, OSError) as e:
        report(f"cannot read pending notices {files.pending}: {e}; "
               "left as they are", reported)
        return None


def read_mark(files):
    try:
        with open(files.mark, encoding="utf-8") as f:
            return set(f.read().split())
    except FileNotFoundError:
        return set()


def reload_from_main(files, lock, bins):
    """Before each batch of turns (so also before the first), re-executes
    main's copy of this file when the running one is another (a drainer a
    lane started), with the same STATE and lock descriptor. execv keeps the
    descriptor and its flock (man 2 execve, flock(2)); the unread and
    reported sets are lost, and the new drainer lists the inbox afresh.
    execve closes a close-on-exec descriptor, and Python opens them so (PEP
    446): pass_fds cleared the flag in a spawned drainer, and
    os.set_inheritable (the os module docs) makes sure of it.

    A drainer on main's own file reloads too when the identity of main's
    files (liveness_scan.code_identity) differs from the one it loaded. The
    scan's P2 compares that identity, which the drainer logs at load
    ("code: ID PID SCRIPT"), with main's: a reload keeps the start time
    and the pid (execve), so the start cannot say what runs."""
    main = main_script(SCRIPT)
    if main != SCRIPT:
        report(f"reload: {SCRIPT} -> {main}")
    else:
        now = liveness_scan.code_identity(main)
        if now == CODE:
            return
        report(f"reload: code {CODE} -> {now}")
    os.set_inheritable(lock, True)
    os.execv(sys.executable, drainer_argv(main, files, lock, bins))


def drain(files, lock, environ, bins):
    """The drainer: runs turns while it holds the session lock `lock`, then
    releases it and lists once more (the model's Release, Recheck and
    Retry)."""
    unread = set()
    reported = set()
    report(f"code: {CODE} {os.getpid()} {SCRIPT}")
    while lock is not None:
        reload_from_main(files, lock, bins)
        drain_held(files, environ, bins, unread, reported)
        os.close(lock)
        # Checked after the release: a sweep that follows the removal of
        # the mark finds the lock free, and one before it finds the mark.
        if interactive(files):
            return
        # A message linked after the last listing, whose send found the
        # lock still held, is read by this listing's holder.
        if batch(files, reported)[2] <= unread:
            return
        lock = try_lock(files)


def batch(files, reported):
    """(names, legacy notices, keys): what a turn would read now, and the
    keys the mark holds for it."""
    names = listing(files, reported)
    legacy = read_legacy(files, reported)
    return names, legacy, set(names) | ({LEGACY} if legacy else set())


# The tools with which a turn leaves a timer that wakes the CLI later: while
# its stdin is open the CLI lives on and the wakeup starts a turn
# (docs/plan/notes/foreman-session-design-2026-11-01.md, tests t1 and t2).
TIMER_TOOLS = ("ScheduleWakeup", "CronCreate")

# The statuses with which a background task's task_updated event says it
# ended (docs/plan/notes/f1078-stream/captures/idle_order.txt).
TASK_ENDS = ("completed", "failed", "killed", "stopped")


class LiveFeed:
    """Messages written to a running claude CLI's stdin: the model's Relist,
    Stream, Echo, EchoLost, CloseStdin and Unstream (formal/foreman_inbox.tla,
    F534).

    A turn can last for hours, and the CLI reads stdin while it works
    (`claude --help`: --input-format stream-json is "realtime streaming
    input"), so the drainer keeps the pipe open and writes each batch that
    lands as one user message. The watcher thread blocks on an inotify
    descriptor of the inbox (no timer); each event, the echo of a streamed
    message and each result calls deliver, which lists the inbox as a drain
    does. One streamed batch is outstanding at a time, so the mark is the
    outstanding batch's; the CLI's replay of that message, with the text
    written, is its read and the ack (--replay-user-messages: "re-emit
    user messages ... on stdout"; a real claude marks it isReplay, and it
    replays other messages too, a finished background task for one).

    A result ends stdin, and the CLI exits, unless something holds it: a
    wakeup (a turn called a TIMER_TOOLS tool) or a background task the
    stream announced and has not ended (F1078). Then the CLI lives on, in
    its wakeup loop or to take a turn from the task's notification, and
    stdin stays open for the messages that land (the closeIdle bug of the
    model), until the CLI is ended. A result after an error, or the second
    result of a batch the CLI never echoed, ends stdin too, if nothing is
    held; the batch stays in the mark and the next turn reads it again as
    one that may repeat.

    The tasks are those a `system` event, background_tasks_changed, last
    listed (`tasks_changed`): the stream announces each task and its end,
    where a child process of the CLI is no sign of one (a stdio MCP server
    is a child of the CLI for its whole life, and /proc's `children` file
    exists only with CONFIG_PROC_CHILDREN, default n).

    `lock` guards the state, never a write to the pipe: a full pipe blocks
    the write until the CLI reads, and the CLI may be waiting for this
    drainer to read its stdout (`writing` is set while any write is in flight).
    """

    def __init__(self, files, unread, reported):
        self.files = files
        self.unread = unread
        self.reported = reported
        self.lock = threading.Lock()
        self.stdin = None
        self.armed = False
        self.pending = None
        self.scheduled = False
        self.held = False
        # The ids of the background tasks the stream last listed as running.
        self.tasks = frozenset()
        # A turn runs: from the first batch, and from each batch written,
        # to its result.
        self.turn = True
        # A task ended since the last result or init: the CLI starts a turn
        # of its own from the notification.
        self.ended = False
        self.waited = 0
        self.writing = threading.Event()
        self.writes = 0
        self.ack_error = None
        # {tool_use_id: rule} of the comply refusals this turn has seen.
        self.comply = {}
        self.wake = None
        self.thread = None

    def attach(self, stdin):
        """Takes the CLI's stdin and starts watching the inbox, before the
        first batch is written, so that no message links unseen."""
        self.stdin = stdin
        inotify = LIBC.inotify_init1(IN_CLOEXEC)
        if inotify < 0:
            raise OSError(ctypes.get_errno(), "inotify_init1")
        try:
            os.makedirs(self.files.inbox, exist_ok=True)
            if LIBC.inotify_add_watch(inotify, os.fsencode(self.files.inbox),
                                      IN_CREATE | IN_MOVED_TO) < 0:
                raise OSError(ctypes.get_errno(), "inotify_add_watch")
            self.wake = os.pipe()
            self.thread = threading.Thread(
                target=self._watch, args=(inotify,), daemon=True)
            self.thread.start()
        except (OSError, RuntimeError):
            os.close(inotify)
            if self.wake is not None:
                os.close(self.wake[0])
                os.close(self.wake[1])
                self.wake = None
            self.thread = None
            raise

    def _watch(self, inotify):
        """Wake the feed whenever the recipient's directory changes."""
        try:
            while True:
                ready, _, _ = select.select([inotify, self.wake[0]], [], [])
                if self.wake[0] in ready:
                    return
                os.read(inotify, INOTIFY_READ_SIZE)
                self.deliver()
        except (OSError, ValueError) as e:
            report(f"live delivery stopped: {e}")
        finally:
            os.close(inotify)

    def stop(self):
        """Ends the watcher; call it once the CLI has exited, so that no
        thread is left when the next CLI forks (Turn.start's preexec_fn)."""
        if self.thread is not None:
            os.write(self.wake[1], b"x")
            self.thread.join()
            os.close(self.wake[0])
            os.close(self.wake[1])
            self.thread = None

    def arm(self):
        """The first batch is read and acked: later messages may stream."""
        with self.lock:
            self.armed = True
        self.deliver()

    def deliver(self):
        """Writes the messages now waiting to the CLI; True if it did. A
        failure is reported and leaves the messages queued for the next
        turn."""
        try:
            return self._deliver()
        except OSError as e:
            report(f"live delivery failed: {e}; the messages stay queued")
            return False

    def _deliver(self):
        with self.lock:
            if (not self.armed or self.stdin is None
                    or self.pending is not None):
                return False
            if interactive(self.files):
                return False
            names, legacy, keys = batch(self.files, self.reported)
            if keys <= self.unread:
                return False
            old_mark = read_mark(self.files)
            write_durably(self.files.mark,
                          "".join(key + "\n" for key in sorted(keys)))
            prompt = prompt_of(self.files, names, legacy, keys & old_mark)
            line = foreman.claude_user_line(prompt)
            stdin = self.stdin
            self.pending = (names, legacy, prompt)
            self.turn = True
            self.waited = 0
            self.writes += 1
            self.writing.set()
        try:
            stdin.buffer.write(line.encode("utf-8", "surrogateescape"))
            stdin.buffer.flush()
        except (OSError, ValueError):
            # The CLI ended after the listing (Unstream): the batch waits
            # for the next turn, and the mark is what it was.
            with self.lock:
                self.pending = None
                self.stdin = None
                if old_mark:
                    write_durably(self.files.mark, "".join(
                        k + "\n" for k in sorted(old_mark)))
                else:
                    os.unlink(self.files.mark)
                    fsync_directory(self.files.directory)
            return False
        finally:
            with self.lock:
                self.writes -= 1
                if not self.writes:
                    self.writing.clear()
        return True

    def replayed(self, text):
        """The CLI replayed a user message: the streamed one, by its text,
        is read and acked (a replay of anything else is no read of it)."""
        with self.lock:
            if self.pending is None or text != self.pending[2]:
                return
            names, legacy, _ = self.pending
            self.pending = None
            try:
                ack(self.files, names, legacy)
            except OSError as e:
                # Not streamed again at once: the keys wait for a new
                # message, as in drain_held.
                self.ack_error = e
                report(f"ack of a streamed batch failed: {e}")
                self.unread |= set(names) | ({LEGACY} if legacy else set())
        self.deliver()

    def timer(self):
        """The turn called a tool that leaves a timer."""
        with self.lock:
            self.scheduled = True

    def turn_started(self):
        """The CLI started a turn (an init event), whether a batch written
        to it or a task's notification started it."""
        with self.lock:
            self.turn = True
            self.ended = False

    def task_ended(self):
        """A background task ended (a task_updated event with an end status,
        a task_notification). A turn follows in 2,317 of the 2,412 ends
        recorded while the CLI was idle (docs/plan/notes/f1078-stream/
        captures/idle_order.txt): the CLI's own from the notification in
        2,244, one that a batch the drainer streamed started in 73. That
        turn's result ends stdin. In 94 of the other 95 the CLI exited,
        with its stdin already ended by the old drainer, which does not show
        what a CLI with open stdin does; the note README beside the capture
        gives the run that did, and formal/README-foreman-inbox.md, "A CLI
        that is never ended", states the limit."""
        with self.lock:
            self.ended = True

    def tasks_changed(self, tasks):
        """The stream listed the background tasks now running (a `system`
        event, background_tasks_changed: a list of {"task_id": ...}, empty
        once none is). An entry with no string task_id is no task.

        A list that goes empty while the CLI is idle and no task ended (no
        turn follows, so no result) ends stdin here, if nothing is held and
        no message is outstanding (the model's IdleEnds). The recorded
        streams hold no such list: an end was announced before each of the
        2,412 empty lists. An empty list that follows an end waits for the
        turn that a notification or a streamed batch starts, since ending
        stdin first would cut that turn off its input (the model's
        TurnNotCut). An announced end with no turn after it, on a CLI that
        stays up, keeps stdin open: a stated limit
        (formal/README-foreman-inbox.md, "A CLI that is never ended")."""
        ids = frozenset(task["task_id"] for task in tasks
                        if isinstance(task, dict)
                        and isinstance(task.get("task_id"), str))
        with self.lock:
            self.tasks = ids
            if (not ids and not self.turn and not self.ended
                    and not self.held and self.pending is None
                    and not self.writes):
                self.close()

    def result(self, failed):
        """A turn ended. With nothing outstanding or waiting and nothing
        held, end stdin, so that the CLI exits; so after an error, if
        nothing is held.

        A wakeup is held from the first turn that calls a TIMER_TOOLS tool
        to the end of the CLI. No turn shows that the wakeup fired and left
        none: a turn that no message started may be a finished background
        task, a recurring timer fires again, and a second timer may still
        be held. A background task is held while the stream's last
        background_tasks_changed lists it (F1078): the CLI takes a turn
        from its notification, and the result of the turn that follows the
        end of the last running task is the one that finds the list empty
        (in the recorded streams an announced end comes before the empty
        list and a turn's init after it, docs/plan/notes/f1078-stream/
        captures/idle_order.txt; `ended` and `turn` keep it). A drainer
        that ends stdin with a ScheduleWakeup or a task held leaves the
        CLI running in its loop and writes none of the messages that land
        after: they stay in the inbox, unread, until the CLI is ended
        (closeIdle of the model); one that never ends stdin loses no
        message, since streaming goes on."""
        with self.lock:
            self.turn = False
            self.ended = False
            if self.scheduled:
                self.held = True
            self.scheduled = False
            if self.stdin is None or self.writes:
                return
            if failed:
                if self.held or self.tasks:
                    report("a turn failed while a wakeup is held or "
                           "background tasks are running: stdin stays "
                           "open, the CLI is not ended")
                else:
                    self.close()
                return
            if self.pending is not None:
                # A message written during this turn is read by the next
                # one; only a batch still not echoed after that turn is
                # lost to the CLI.
                self.waited += 1
                if self.waited >= 2 and not (self.held or self.tasks):
                    self.close()
                return
        if self.deliver():
            return
        with self.lock:
            if not (self.held or self.tasks) and self.pending is None:
                self.close()

    def close(self):
        """Ends stdin; call it with `lock` held."""
        if self.stdin is not None:
            try:
                self.stdin.close()
            except OSError:
                pass
            self.stdin = None

    def finish(self):
        """The CLI has exited. A streamed batch it never echoed is not
        acked, whatever the exit: the mark holds it, and the next turn
        reads it again as one that may repeat (Turn.run)."""
        self.stop()
        with self.lock:
            self.close()


def head_of(f):
    """The text of the open file `f` up to and with its first non-blank
    line: all that is_deciding looks at."""
    head = ""
    for line in f:
        head += line
        if line.strip():
            break
    return head


def is_deciding(text):
    """Whether a message is deciding: it starts with DECIDING, or its first
    non-blank line starts with one of DECIDING_FORMS."""
    if text.startswith(DECIDING):
        return True
    line = text.lstrip().split("\n", 1)[0]
    if GATE_WORD.search(line):
        return True
    return SENDER_PREFIX.sub("", line, count=1).lower().startswith(
        DECIDING_FORMS) or line.lower().startswith(DECIDING_FORMS)


def coordinator_name(state_path, efforts=None):
    """tell.coordinator_name, over this module's roster (DEFAULT_EFFORTS)."""
    return tell.coordinator_name(state_path, efforts or DEFAULT_EFFORTS)


def deciding_by_role(state_path, roles=None, efforts=None):
    """Whether the coordinator whose session file is `state_path`
    (foreman-N.session.json) is named in the roles table as deciding: its
    name is the one the efforts roster gives foreman N. A file, a table or a
    roster that cannot be read or parsed, a table with an entry that is not a
    name, or a state file with no foreman number, is not deciding: the role
    only widens what a coordinator may do."""
    name = coordinator_name(state_path, efforts)
    if name is None:
        return False
    try:
        with open(roles or DEFAULT_ROLES, "rb") as f:
            deciding = {n.lower() for n in tomllib.load(f).get("deciding", [])}
    except (OSError, ValueError, AttributeError, TypeError):
        return False
    return name in deciding


def turn_coordinator(files, names):
    """The lower-case name a turn that reads `names` runs as: the
    coordinator of `files`, or, by priority inheritance (Main, 2026-11-10,
    msg 272), the sender of a deciding message whose class is better than
    its own. The sender is the one recorded on the message file when it was
    queued (recorded_sender), never one the text says (Main, msg 302); a
    message with none inherits nothing, and neither does a table that cannot
    be read."""
    own = coordinator_name(files.state) or UNKNOWN_COORDINATOR
    try:
        table = priority_class.read_classes(priority_class.DEFAULT_CLASSES)
    except (OSError, ValueError):
        return own
    best, best_class = own, priority_class.class_of(own, table)
    for name in names:
        path = os.path.join(files.inbox, name)
        with open(path, encoding="utf-8", errors="surrogateescape") as f:
            head = head_of(f)
        sender = recorded_sender(path)
        if (sender in table and is_deciding(head)
                and table[sender] < best_class):
            best, best_class = sender, table[sender]
    return best


def session_foreman_name(files):
    """The session's own foreman name, foreman-N, read from the state file's
    basename (foreman-N.session.json), or None when the basename is not of
    that form. A follow-up row is the session's own when the leading token of
    its owner cell is this name or the session's roster name (F1233)."""
    number = tell.foreman_number(files.state)
    return "foreman-" + number if number is not None else None


def _owner_token(owner):
    """The owner of a follow-up row (F1233): the leading token of its owner
    cell, lower-cased, a foreman-N or a roster name. What follows it
    (parentheses, a filer, a sub-foreman's parent, a former number) names
    no owner, and a token matches whole, never as a substring ("dijk" is
    not "dijkstra")."""
    tokens = re.findall(r"[0-9A-Za-z-]+", owner)
    return tokens[0].lower() if tokens else ""


def owner_outage_claims(files):
    """The outage claims the session's own foreman owns (F1233): one per open
    OUTAGE follow-up row at the tip of main (admission.outage_rows) whose
    owner cell's leading token (_owner_token) is the session's foreman name
    (session_foreman_name, foreman-N) or the roster name the efforts table
    gives foreman N (coordinator_name). Owners are written as names
    ("Dijkstra (containment)"), so the roster name is the match that
    reaches them. The rows are read at turn time, so the claims are an
    admission input, not part of the inbox model (formal/foreman_inbox.tla).
    A session whose state file names no foreman, or whose rows cannot be
    listed or read, contributes no claim: fail closed, no exception; a
    roster that cannot be read or names no foreman N falls back to the
    foreman-N match alone."""
    name = session_foreman_name(files)
    if name is None:
        return []
    roster = coordinator_name(files.state)
    try:
        rows = admission.outage_rows(admission.TOOLS)
    except OSError:
        return []
    if rows is None:
        return []
    claims = []
    for row, parsed in rows:
        owner = _owner_token(parsed["owner"])
        if owner == name or (roster is not None and roster == owner):
            claims.append({"owner": "outage:" + row, "priority": 1,
                           "outage": row})
    return claims


def turn_claims(files, names):
    """The work claims the deciding messages among `names` donate to their
    turn (admission.py check --work-claims): those recorded on each file
    (CLAIMS_ATTR), else a claim at the class of its recorded sender; and, for
    the session's own foreman, one outage claim per open OUTAGE follow-up row
    whose owner names it (owner_outage_claims, F1233), read from the tip of
    main at turn time. A message that is not deciding donates only its outage
    claims, which need no --deciding (F998); each claim appears once."""
    result = []
    for name in names:
        path = os.path.join(files.inbox, name)
        with open(path, encoding="utf-8", errors="surrogateescape") as stream:
            deciding = is_deciding(head_of(stream))
        text = _attribute(path, CLAIMS_ATTR)
        if not deciding:
            for claim in admission_policy.read_claims(text or "[]"):
                if "outage" in claim and claim not in result:
                    result.append(claim)
            continue
        if text is None:
            sender = recorded_sender(path)
            if sender:
                try:
                    table = priority_class.read_classes(
                        priority_class.DEFAULT_CLASSES)
                except (OSError, ValueError):
                    continue
                if sender in table:
                    result.append({"owner": f"{files.state}:{name}",
                                   "priority": table[sender]})
            continue
        for claim in admission_policy.read_claims(text):
            if claim not in result:
                result.append(claim)
    for claim in owner_outage_claims(files):
        if claim not in result:
            result.append(claim)
    return result


def admission_refusal(files, state, names, environ, *, claims):
    """Why admission does not admit the turn that reads `names`, or None:
    `admission.py check --model M --priority 3`, with --deciding when a
    message is deciding (is_deciding). A model of no pool is admitted. A command
    that cannot run, does not answer in time or exits 0 without
    `admitted: M` is no answer, and refuses (the drainer fails closed).
    `claims` is the turn's already-computed work claims.
    """
    deciding = deciding_by_role(files.state)
    queued_at = None
    for name in names:
        with open(os.path.join(files.inbox, name), encoding="utf-8",
                  errors="surrogateescape") as f:
            deciding = deciding or is_deciding(head_of(f))
            # The open file's own time: a stat by name could find the
            # message gone, which would be no queue age.
            mtime = os.fstat(f.fileno()).st_mtime
        queued_at = mtime if queued_at is None else min(queued_at, mtime)
    # Every Claude coordinator draws the Claude pools, whatever its alias.
    model = ("claude" if state.get("backend") == "claude"
             else state.get("model") or "")
    cmd = shlex.split(environ.get("DCFS_ADMISSION_CMD") or DEFAULT_ADMISSION)
    cmd += ["check", "--model", model, "--priority", "3", "--coordinator",
            turn_coordinator(files, names)]
    cmd += ["--work-claims", json.dumps(claims)]
    if environ.get("DCFS_TURN_RESERVATION"):
        cmd += ["--reservation-id", environ["DCFS_TURN_RESERVATION"]]
    # The turns waiting in the other sessions' inboxes are the queued work
    # admission's scarcity witness weighs (F941); this one is not queued
    # work against itself.
    # Coordinator chains are funded at the seats the session files beside
    # this one hold now (Main 393).
    cmd += ["--queued-from-sessions", os.path.dirname(files.state),
            "--chain-from", os.path.dirname(files.state),
            "--session-state", files.state,
            "--cost-measurements", COST_MEASUREMENTS]
    if queued_at is not None:
        stamp = datetime.datetime.fromtimestamp(
            queued_at, datetime.timezone.utc).isoformat()
        cmd += ["--queued-at", stamp]
    if deciding:
        cmd.append("--deciding")
    # The lease is Anthropic's one-hour cache, measured on Claude transcripts:
    # no other backend is asked a turn or given a lease.
    leased = state.get("backend") == "claude"
    warm = leased and lease_is_open(files)
    if leased:
        cmd += ["--turn", "warm" if warm else "cold"]
    else:
        # Non-Claude turns have no cache lease, but the producer's whole-turn
        # maxima still price them under WAITING_TURN_KIND (a cold turn), not
        # the worker kind "job".
        cmd += ["--job-kind", admission_policy.WAITING_TURN_KIND]
    try:
        done = subprocess.run(cmd, env=environ, capture_output=True,
                              text=True, timeout=ADMISSION_SECONDS)
    except (OSError, subprocess.SubprocessError) as e:
        return f"admission gave no answer ({type(e).__name__})"
    if done.returncode != 0:
        return (done.stderr.strip()
                or f"admission exited {done.returncode} without a reason")
    if f"admitted: {model}" not in done.stdout.splitlines():
        return f"admission gave no answer (it did not say admitted: {model})"
    if leased and not warm:
        write_durably(files.lease, json.dumps({"since": time.time()}))
    return None


def complete_reservation(environ):
    """Completion is evidence of an end, never evidence of meter coverage."""
    key = environ.get("DCFS_TURN_RESERVATION")
    if not key:
        return
    cmd = shlex.split(environ.get("DCFS_ADMISSION_CMD") or DEFAULT_ADMISSION)
    try:
        done = subprocess.run(
            cmd + ["reservation-complete", "--reservation-id", key],
            env=environ, capture_output=True, text=True,
            timeout=ADMISSION_SECONDS)
        if done.returncode:
            report("reservation completion not recorded: "
                   + done.stderr.strip())
    except (OSError, subprocess.SubprocessError) as error:
        report(f"reservation completion not recorded ({type(error).__name__})")


def lease_is_open(files):
    """Whether the coordinator's last cold admission is younger than
    LEASE_SECONDS: its turns are warm. The lease is fixed (a warm turn does
    not extend it) and written at admission, before the turn runs. A lease
    that cannot be read is no lease, and the turn is asked cold."""
    try:
        with open(files.lease, encoding="utf-8") as f:
            since = float(json.load(f)["since"])
    except (OSError, ValueError, KeyError, TypeError):
        return False
    return 0 <= time.time() - since < LEASE_SECONDS


def defer(files, reason, keys, unread, reported):
    """Leaves the batch queued with STATE.deferred naming the reason: the
    drainer ends, and the next try is a new message or a sweep (the model's
    Defer). The reason goes to STATE.drain.log once per drainer (`reported`).
    `at` is the time of this refusal; `since` is the time of the first of an
    unbroken run of them, kept over later refusals (the file goes when a turn
    is admitted), which is what the sweep orders coordinators of a class by."""
    now = time.time()
    since = now
    try:
        with open(files.deferred, encoding="utf-8") as f:
            earlier = json.load(f).get("since")
        if isinstance(earlier, (int, float)) and not isinstance(
                earlier, bool) and earlier <= now:
            since = earlier
    except (OSError, ValueError, AttributeError):
        pass
    write_durably(files.deferred, json.dumps(
        {"reason": reason, "at": now, "since": since}) + "\n")
    unread |= keys
    report(f"deferred: {reason}; the messages stay queued until admission "
           "admits the turn", reported)


def login_environment(files, environ):
    """`environ` for the session's turns: under the Claude login its state
    names (`config_dir`, a configuration directory), else under none, which
    is the CLI's default login. The drainer's own environment is its first
    sender's, who may run under another login; the turn, the admission that
    judges it and the runs it starts all take the session's (admission.py
    account_pools)."""
    with open(files.state, encoding="utf-8") as f:
        named = json.load(f).get("config_dir")
    env = {k: v for k, v in environ.items() if k != "CLAUDE_CONFIG_DIR"}
    if named:
        if named.startswith("~"):
            named = env.get("HOME", "~") + named[1:]
        env["CLAUDE_CONFIG_DIR"] = os.path.normpath(named)
    return env


def drain_held(files, environ, bins, unread, reported):
    """Runs a turn per listing until one is empty. `unread` gathers the
    keys of turns that ended before their read (the CLI failed to start the
    turn) or whose ack failed: they are not tried again until a new message
    comes, which is the next try's event."""
    while True:
        names, legacy, keys = batch(files, reported)
        if keys <= unread:
            return
        if interactive(files):
            # Left queued; drain() returns after it releases the lock.
            return
        environ = login_environment(files, environ)
        turn_env = dict(environ, DCFS_TURN_RESERVATION=os.urandom(16).hex())
        with open(files.state, encoding="utf-8") as f:
            state = json.load(f)
        claims = turn_claims(files, names)
        reason = admission_refusal(files, state, names, turn_env,
                                   claims=claims)
        if reason:
            defer(files, reason, keys, unread, reported)
            return
        try:
            os.unlink(files.deferred)
        except FileNotFoundError:
            pass
        old_mark = read_mark(files)
        write_durably(files.mark, "".join(key + "\n" for key in sorted(keys)))
        completed = False

        def complete_once():
            # Once: a repeated completion moves the recorded end later
            # (admission_reservations.Ledger.complete keeps the later one),
            # and a live CLI's exit may be hours after its turn's result.
            nonlocal completed
            if not completed:
                completed = True
                complete_reservation(turn_env)

        if not run_batch(files, turn_env, bins, names, legacy,
                         keys & old_mark, unread, reported, complete_once,
                         claims=claims):
            unread |= keys
        complete_once()
        liveness_scan.after_event(files.directory, environ)


# The days of its own turns' cost a coordinator is told at each turn.
SPEND_DAYS = 7


def record_spend(files, event, now=None):
    """Append the cost of the turn that the `result` event `event` ends
    to STATE.spend.jsonl: the CLI's own list-price figure for the models
    used since the last result. The record is for spend_note; one that
    cannot be written is reported and changes nothing."""
    usage = event.get("model_usage_since_last_result")
    if event.get("type") != "result" or not isinstance(usage, dict):
        return
    try:
        usd = sum(float(model["costUSD"]) for model in usage.values())
        now = now or datetime.datetime.now(datetime.timezone.utc)
        with open(files.spend, "a", encoding="utf-8") as f:
            f.write(json.dumps({"at": now.isoformat(), "usd": usd}) + "\n")
    except (OSError, KeyError, TypeError, ValueError) as error:
        report(f"turn cost not recorded ({type(error).__name__})")


def spend_note(files, now=None):
    """What the coordinator's own turns cost over the last SPEND_DAYS
    days, as a line for its next turn's prompt, or None when nothing is
    recorded. A coordinator's turn costs its whole context on every tool
    call, and nothing else shows a coordinator that
    (docs/rules/process/pace-claude-quota.md)."""
    now = now or datetime.datetime.now(datetime.timezone.utc)
    since = now - datetime.timedelta(days=SPEND_DAYS)
    costs = []
    try:
        with open(files.spend, encoding="utf-8") as f:
            for line in f:
                try:
                    row = json.loads(line)
                    if datetime.datetime.fromisoformat(row["at"]) >= since:
                        costs.append(float(row["usd"]))
                except (ValueError, KeyError, TypeError):
                    continue
    except OSError:
        return None
    if not costs:
        return None
    total = sum(costs)
    return (f"quota note: your turns cost ${total:.2f} at list prices over "
            f"the last {SPEND_DAYS} days ({len(costs)} turns, "
            f"${total / len(costs):.2f} a turn). Each tool call you make "
            "re-reads your whole context on your pool; a worker's step "
            "does not. Send hands-on work to workers.")


def prompt_of(files, names, legacy, repeated):
    """One block per message: its id and its text (README, answer 6),
    after the coordinator's spend note when it has one (spend_note)."""
    blocks = [(f"pending-{i}", LEGACY in repeated, text)
              for i, text in enumerate(legacy or (), 1)]
    for name in names:
        with open(os.path.join(files.inbox, name), encoding="utf-8",
                  errors="surrogateescape") as f:
            blocks.append((str(int(name)), name in repeated, f.read()))
    note = spend_note(files)
    return "\n\n".join(([note] if note else []) + [
        f"message {key}{' ' + MAY_REPEAT if repeat else ''}:\n{text}"
        for key, repeat, text in blocks])


def ack(files, names, legacy):
    """Deletes the batch and clears the mark (the model's Ack and Clear)."""
    inbox.remove(files, names)
    if legacy:
        # The version before the inbox wrote the file only under a blocking
        # flock of STATE.lock, the session lock this drainer has held since
        # it read the file: no notice was added in between.
        os.unlink(files.pending)
    os.unlink(files.mark)
    fsync_directory(files.directory)


def run_batch(files, environ, bins, names, legacy, repeated, unread,
              reported, on_end=None, *, claims):
    """One turn with every listed message; returns whether it read them.
    A claude turn calls on_end at each result (Turn.run); the other CLIs
    exit at their turn's end, after which the caller completes it. `claims`
    is the turn's already-computed work claims."""
    ids = [f"pending-{i}" for i in range(1, len(legacy or ()) + 1)]
    ids += [str(int(name)) for name in names]

    kept = "kept in the inbox for the next turn"

    def failed(error, fate):
        report(f"message(s) {', '.join(ids)}: {error}; {fate}")

    with open(files.state, encoding="utf-8") as f:
        state = json.load(f)
    backend = state.setdefault("backend", "opencode")
    # The runs the turn starts ask admission as the coordinator it runs as.
    turn = Turn(files, state, dict(
        environ, DCFS_COORDINATOR=turn_coordinator(files, names),
        DCFS_WORK_CLAIMS=json.dumps(claims),
        DCFS_TURN_ORIGINS=json.dumps(turn_origins(files, names))), bins)
    if "session" not in state:
        # The first turn only learns the session ID: the messages run after
        # the ID is saved and in the environment, so the runs they start can
        # name this session as their launcher.
        bootstrap = turn.run(BOOTSTRAP, None, None)
        session = {"claude": foreman.claude_session_id,
                   "agy": foreman.agy_conversation_id,
                   "opencode": foreman.opencode_session_id}[backend](
                       bootstrap.events)
        if not session:
            failed("coordinator bootstrap returned no session ID: "
                   f"{bootstrap.error or ''} {bootstrap.output}", kept)
            return False
        if bootstrap.error:
            failed(f"coordinator bootstrap: {bootstrap.error}", kept)
            return False
        state["session"] = session
        dashboard_lanes.write_atomic(files.state, json.dumps(state) + "\n")
    # A claude turn takes later messages on its stdin; the other CLIs read
    # one prompt (README, "Live turns").
    feed = LiveFeed(files, unread, reported) if backend == "claude" else None
    result = turn.run(prompt_of(files, names, legacy, repeated),
                      state["session"], lambda: ack(files, names, legacy),
                      feed, on_end if feed else None)
    # The mark is cleared last, so a message a failed ack left is still in
    # it: a later turn reads it as one that may repeat. This drainer does
    # not try it again, as after a turn that did not read.
    left = ("a message the ack left is read by a later turn, marked as one "
            "that may repeat")
    if result.error:
        failed(result.error, left if result.ack_error else
               "read, so not sent again" if result.read else kept)
    if result.ack_error:
        failed(f"the ack failed: {result.ack_error}", left)
        return False
    return result.read


def turn_mark(event, **fields):
    """A turn-log line stamping a turn's start or end (milliseconds, as
    opencode's events): every backend's turns get a span measurement can
    read (F949), which a Claude result line and opencode's steps lack."""
    return json.dumps(dict({"type": "dcfs_turn", "event": event,
                            "timestamp": int(time.time() * 1000)},
                           **fields)) + "\n"


class Turn:
    """A CLI process per turn. The CLI holds the turn lock, not the drainer:
    a CLI whose drainer died runs on until the kill lands, and holds the
    lock until then, so the next drainer's turn waits for it
    (formal/README-foreman-inbox.md, Decisions, the turn lock)."""

    def __init__(self, files, state, environ, bins):
        self.files = files
        self.state = state
        self.backend = state["backend"]
        self.bins = bins
        # The batch's origins go in the turn's start stamp, not into the
        # environment of what the turn starts.
        environ = dict(environ)
        self.origins_text = environ.pop("DCFS_TURN_ORIGINS", None)
        if self.backend == "opencode":
            self.env = foreman.opencode_env(
                environ, state["lane"],
                foreman.opencode_config(False, state["model"]),
                worker_scratch=True)
        else:
            self.env = foreman.worker_env(environ, state["lane"])
            # PWD names the lane for a child that reads it, as opencode_env
            # sets it; the CLI stores a session per directory, which cwd
            # sets.
            self.env["PWD"] = state["lane"]

    def origins(self):
        """The batch's message origins (turn_origins), or [] if none."""
        try:
            value = json.loads(self.origins_text or "[]")
        except ValueError:
            return []
        return value if isinstance(value, list) else []

    def command(self, prompt, session):
        # claude and agy read the prompt as one stream-json line and exit
        # when stdin ends after the turn; foreman's own sessions write the
        # same lines (ClaudeSession.send, run_stream_session).
        if self.backend == "claude":
            # The permission setup of a foreman write job, plus the
            # cross-session tools, so a turn can reach "Dircachefs Main"
            # (F391); one comma-joined --allowedTools, not a second flag.
            cmd = foreman.claude_command(
                self.bins["claude"], self.state["model"], None, False,
                auto_compact_tokens=COORDINATOR_AUTO_COMPACT_WINDOW_TOKENS,
                resume=session)
            idx = cmd.index("--allowedTools")
            cmd[idx + 1] += "," + ",".join(CLAUDE_CROSS_SESSION_TOOLS)
            return (cmd + ["--replay-user-messages"],
                    foreman.claude_user_line(prompt))
        if self.backend == "agy":
            return (foreman.agy_command(
                self.bins["agy"], self.state["model"], conversation=session),
                foreman.agy_user_line(prompt))
        return foreman.opencode_command(
            self.bins["opencode"], self.state["model"], session), prompt

    def run(self, prompt, session, on_read, feed=None, on_end=None):
        """Runs one turn; calls on_read once the CLI has read the prompt.
        With `feed`, the CLI's stdin stays open for the messages that land
        during the turn (LiveFeed). on_end is called at each result: the
        first ends the turn the prompt started, while a CLI that holds a
        wakeup lives on (Main 666); later ones end streamed batches and
        wakeups, which no reservation charges, and on_end ignores them."""
        if session:
            # claude and agy routes carry the model too: a route-only wake
            # (wake_orchestrator.py) has no state file to read it from.
            route = f"{self.backend} {session}"
            if self.backend != "opencode":
                route += " " + self.state["model"]
            self.env["DCFS_DISPATCHER"] = route
            self.env["DCFS_DISPATCHER_STATE"] = self.files.state
        cmd, stdin = self.command(prompt, session)
        result = Outcome()
        is_read = read_event(self.backend)
        with tempfile.TemporaryFile() as given, \
                tempfile.TemporaryFile() as errors:
            given.write(stdin.encode("utf-8", "surrogateescape"))
            given.seek(0)
            try:
                cli = self.start(cmd, subprocess.PIPE if feed else given,
                                 errors)
            except (OSError, subprocess.SubprocessError) as e:
                result.error = str(e)
                return result
            if feed is not None:
                try:
                    feed.attach(cli.stdin)
                    cli.stdin.buffer.write(
                        stdin.encode("utf-8", "surrogateescape"))
                    cli.stdin.buffer.flush()
                except (OSError, RuntimeError) as e:
                    cli.kill()
                    cli.wait()
                    cli.stdout.close()
                    feed.finish()
                    result.error = str(e)
                    return result
            origin = {
                "reservation": self.env.get("DCFS_TURN_RESERVATION"),
                "coordinator": self.env.get("DCFS_COORDINATOR"),
                "coordinator_state": self.files.state,
                "model": self.state["model"],
                "backend": self.backend}
            started = False
            try:
                with cli:
                    try:
                        with open(self.files.turns, "a",
                                  encoding="utf-8") as record:
                            record.write(turn_mark(
                                "start", origins=self.origins(), **origin))
                            record.flush()
                            started = True
                            try:
                                for line in cli.stdout:
                                    record.write(line)
                                    result.output += line
                                    event = parse(line)
                                    if event is None:
                                        continue
                                    result.events.append(event)
                                    record_spend(self.files, event)
                                    if on_read and not result.read and (
                                            is_read(event) or (
                                                feed is not None
                                                and event.get("type")
                                                == "result"
                                                and not event.get(
                                                    "is_error"))):
                                        self.acknowledge(result, on_read,
                                                         feed)
                                    if feed is not None:
                                        self.stream_event(feed, event)
                                    if on_end and event.get(
                                            "type") == "result":
                                        on_end()
                            finally:
                                # A last line the CLI left unended, or an
                                # unwind in the middle of one, must not take
                                # the end mark onto its line.
                                if result.output and not (
                                        result.output.endswith("\n")):
                                    record.write("\n")
                        # A CLI may close its stdout and write its error
                        # after, so the error is read once the CLI has
                        # exited. The record, STATE.turns.jsonl, is closed
                        # at the end of cli.stdout, before cli.wait().
                        cli.wait()
                    except BaseException:
                        # Popen.__exit__ waits for the CLI, which a held
                        # wakeup keeps alive.
                        cli.kill()
                        raise
            except BaseException:
                # The watcher thread and the pipe's descriptors end with
                # the turn, whatever ended it.
                if feed is not None:
                    feed.finish()
                raise
            finally:
                # The end mark of every turn that has its start, appended
                # once the CLI is reaped, on a clean end and on an unwind.
                if started:
                    with open(self.files.turns, "a",
                              encoding="utf-8") as record:
                        record.write(turn_mark(
                            "end", returncode=cli.returncode, **origin))
            errors.seek(0)
            stderr = errors.read().decode("utf-8", "replace")
        if stderr:
            with open(self.files.turns, "a", encoding="utf-8") as record:
                record.write(stderr if stderr.endswith("\n")
                             else stderr + "\n")
        result.error = foreman.coordinator_error(self.backend, result.events)
        if cli.returncode:
            result.error = (f"{self.backend} exited {cli.returncode}: "
                            f"{stderr} {result.output}")
        if on_read and not result.read and not result.error:
            # A turn that ended well has read its prompt; for opencode this
            # is the read (read_event).
            self.acknowledge(result, on_read, feed)
        if feed is not None:
            result.ack_error = result.ack_error or feed.ack_error
            feed.finish()
        return result

    @staticmethod
    def stream_event(feed, event):
        """An event of the stream, after the first batch's read: a replay
        of a user message with a text content (a tool result's is a list)
        may be the echo of a streamed message, a tool call that leaves a
        timer keeps stdin open, so does a background task that the list of
        background_tasks_changed names, and a result ends a turn of the
        stream."""
        content = foreman.message_content(event)
        for call, rule in foreman.comply_refusals(event).items():
            if call not in feed.comply:
                feed.comply[call] = rule
                report(f"comply refusal {rule}, turn continues")
        if event.get("type") == "user" and isinstance(content, str):
            feed.replayed(content)
        elif event.get("type") == "assistant" and isinstance(content, list):
            if any(block.get("name") in TIMER_TOOLS for block in content
                   if isinstance(block, dict)
                   and block.get("type") == "tool_use"):
                feed.timer()
        elif event.get("type") == "system":
            Turn.system_event(feed, event)
        elif event.get("type") == "result":
            # claude_turn_error counts a refused tool call as a failed turn,
            # except a comply refusal of bash_guard.
            feed.result(bool(event.get("is_error")
                             or foreman.hard_denials(event, feed.comply)))

    @staticmethod
    def system_event(feed, event):
        """A `system` event: the CLI starts a turn (init), a background
        task ends (task_updated with an end status, task_notification) or
        the list of running tasks changes."""
        subtype = event.get("subtype")
        if subtype == "init":
            feed.turn_started()
        elif subtype == "task_notification":
            feed.task_ended()
        elif subtype == "task_updated":
            patch = event.get("patch")
            if isinstance(patch, dict) and patch.get("status") in TASK_ENDS:
                feed.task_ended()
        elif subtype == "background_tasks_changed":
            tasks = event.get("tasks")
            feed.tasks_changed(tasks if isinstance(tasks, list) else [])

    @staticmethod
    def acknowledge(result, on_read, feed=None):
        """Calls on_read, the ack, once. An ack that fails is kept in
        result.ack_error: the turn runs on, since its CLI has read the
        prompt, and the drainer reports it after the turn."""
        result.read = True
        try:
            if feed is None:
                on_read()
            else:
                with feed.lock:
                    on_read()
        except OSError as e:
            result.ack_error = e
            return
        if feed is not None:
            feed.arm()

    def start(self, cmd, stdin, stderr):
        """Starts the CLI, which takes the turn lock before it runs.

        In the child, between fork and exec (preexec_fn): PR_SET_PDEATHSIG
        SIGKILL, so the CLI dies with this drainer (man 2 prctl: "the signal
        will be sent when that thread terminates"; this is the drainer's one
        thread), then the getppid() check, since no signal comes for a
        parent that died before the prctl (man 2 prctl), then the turn lock:
        fcntl.lockf without LOCK_NB, an F_SETLKW record lock that waits while
        an older CLI, an orphan included, holds it, is "not inherited by a
        child created via fork(2), but [is] preserved across an execve(2)"
        and is "automatically released when the process terminates"
        (man 2 fcntl). The turn file's descriptor is the child's only one of
        the file (closing any loses the lock, man 2 fcntl), and pass_fds
        keeps it open across close_fds and the exec; that the CLI holds the
        lock is what //tools/agents:foreman_session_test checks (F_GETLK
        names its pid). Popen returns once the exec is done
        (Lib/subprocess.py, _execute_child, reads the child's error pipe
        until then), so this drainer waits here for the turn lock.
        """
        drainer = os.getpid()
        turn = os.open(self.files.turn, os.O_RDWR | os.O_CREAT, 0o600)

        def take_turn():
            if LIBC.prctl(PR_SET_PDEATHSIG, ctypes.c_ulong(signal.SIGKILL),
                          ctypes.c_ulong(0), ctypes.c_ulong(0),
                          ctypes.c_ulong(0)):
                raise OSError(ctypes.get_errno(), "prctl(PR_SET_PDEATHSIG)")
            if os.getppid() != drainer:
                raise OSError("the drainer died before the turn started")
            fcntl.lockf(turn, fcntl.LOCK_EX)

        try:
            return subprocess.Popen(
                cmd, stdin=stdin, stdout=subprocess.PIPE, stderr=stderr,
                cwd=self.state["lane"], env=self.env, pass_fds=(turn,),
                preexec_fn=take_turn, encoding="utf-8", errors="replace")
        finally:
            os.close(turn)


class Outcome:
    """What a turn did: its events and output, whether it read, its error
    and the error of its ack."""

    def __init__(self):
        self.events = []
        self.output = ""
        self.read = False
        self.error = None
        self.ack_error = None


def parse(line):
    """The JSON object of a line of a CLI's output, or None."""
    events = foreman.stream_events(line)
    return events[0] if events else None


def parse_args(argv):
    """The command line of a call. `--deciding` goes before the state file:
    the producers (foreman.py, wake_orchestrator.py, tell.py) put it there,
    since an optional message after a flag that follows the state file is
    refused by older argparse (the host's 3.12); every Python refuses it
    here, so the order is not the interpreter's to decide."""
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("state_file")
    parser.add_argument(
        "message", nargs="?",
        help="omitted, the call only sweeps: it starts a drainer if "
        "messages wait and none runs")
    parser.add_argument(
        "--deciding", action="store_true",
        help="MESSAGE orders a land, is a verdict or is Main's: its turn "
        "asks admission as a deciding job (never bypassing the ceiling)")
    parser.add_argument("--lane")
    parser.add_argument("--model")
    parser.add_argument(
        "--backend", choices=("auto",) + BACKENDS, default=None,
        help="the CLI of a new coordinator; auto picks it from the model "
        "name as foreman.py does")
    parser.add_argument("--opencode-bin", default="opencode")
    parser.add_argument("--claude-bin", default="claude")
    parser.add_argument("--agy-bin", default="agy")
    parser.add_argument("--work-claims", default=None)
    parser.add_argument(
        "--drain-fd", type=int,
        help="run as the drainer that holds the session lock on this "
        "descriptor (what a call starts)")
    args = parser.parse_args(argv)
    if args.message is not None and "--deciding" in argv:
        # The message is the first argument after the state file that is
        # not a flag of the call: the flag may precede both or follow both.
        flag = argv.index("--deciding")
        if argv.index(args.state_file) < flag < argv.index(args.message):
            parser.error("--deciding goes before the state file")
    return args


def main(argv, environ=os.environ):
    args = parse_args(argv)
    files = Files(args.state_file)
    bins = {"opencode": args.opencode_bin, "claude": args.claude_bin,
            "agy": args.agy_bin}
    if args.drain_fd is not None:
        drain(files, args.drain_fd, environ, bins)
        return 0
    status = 0
    if args.message is not None and interactive(files):
        # F520 stage 2 has not landed: a live session has no reader or ack
        # for its inbox, so a queued message would sit unread (Main 100).
        print(f"foreman_session: {args.state_file} is an interactive "
              f"session, nothing reads its inbox: {args.message!r} not "
              "queued; use SendMessage to <session name>",
              file=sys.stderr)
        status = 3
    elif args.message is not None:
        try:
            configure(files, args.lane, args.model, args.backend)
            if args.work_claims is not None:
                claims = admission_policy.read_claims(args.work_claims)
            else:
                # A claim this turn passes on unasked arrives row-scoped.
                claims = admission_policy.row_scoped(
                    admission_policy.read_claims(
                        environ.get("DCFS_WORK_CLAIMS", "[]")))
            queue(files, args.message, args.deciding,
                  sender_of_environment(environ), claims=claims,
                  origin=environ)
        except (OSError, ValueError) as e:
            print(f"foreman_session: {args.message!r} not queued: {e}",
                  file=sys.stderr)
            status = 1
    # Every call tries the lock while messages wait: the send's own try,
    # and the sweep of a call without a message or whose send failed.
    try:
        kick(files, environ, bins)
    except OSError as e:
        print(f"foreman_session: no drainer started: {e}; the next call "
              "starts one", file=sys.stderr)
    liveness_scan.after_event(files.directory, environ)
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
