#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create or message a persistent coordinator, not a bounded --single job.

Usage: foreman_session.py STATE_FILE [MESSAGE] [--lane DIR --model MODEL]
                          [--backend auto|agy|claude|opencode]

The first call needs lane and model. Later calls use the saved session,
directory and model. Ending a turn is waiting; no completion marker is used.

A call queues MESSAGE in the coordinator's inbox and returns: its exit status
says only whether the message is durably queued. A detached drainer runs the
coordinator's turns, one CLI process per turn with every message waiting, and
reports a turn that fails in STATE.drain.log. A call without a message is a
sweep: it starts a drainer if messages wait and none runs. The design is the
model formal/foreman_inbox.tla (formal/README-foreman-inbox.md). The files of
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
`"mode": "interactive"` (F520, stage 1): it gets no headless turn and its
messages stay queued. Mark by hand so that no turn writes the session at
the same time: write STATE atomically (a temporary file, then `mv`); start
the live session only when no `--drain-fd` process holds STATE.lock; to go
headless again, close the live session first, remove the mark, then run a
sweep. A sender running a copy from before F520 ignores the mark.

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
import fcntl
import json
import os
import re
import signal
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dashboard_lanes  # noqa: E402
import foreman  # noqa: E402
import wake_orchestrator  # noqa: E402


BACKENDS = ("agy", "claude", "opencode")

# A message's name: the counter's value in decimal, zero-padded to the 20
# digits of 2^64 - 1, so that names sort as numbers
# (formal/README-foreman-inbox.md, answer 7).
NAME = re.compile(r"[0-9]{20}")
# The key of the notices of STATE.pending.jsonl in the mark and a batch.
LEGACY = "pending"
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


class Files:
    """The paths the module docstring lists, made absolute: the CLI runs in
    the lane and finds STATE through DCFS_DISPATCHER_STATE."""

    def __init__(self, state):
        self.state = os.path.abspath(state)
        self.directory = os.path.dirname(self.state)
        self.inbox = self.state + ".inbox"
        self.counter = self.state + ".seq"
        self.seq_lock = self.state + ".seq.lock"
        self.lock = self.state + ".lock"
        self.turn = self.state + ".turn"
        self.mark = self.state + ".mark"
        self.turns = self.state + ".turns.jsonl"
        self.log = self.state + ".drain.log"
        self.pending = self.state + ".pending.jsonl"


def fsync_directory(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def write_durably(path, text):
    """Replaces `path` by `text`: a temporary file, fsynced and renamed over
    it, and the directory fsynced. Its one writer holds the lock of the file
    (the counter's or the session lock), so the temporary name is its own."""
    with open(path + ".tmp", "w", encoding="utf-8") as f:
        f.write(text)
        f.flush()
        os.fsync(f.fileno())
    os.replace(path + ".tmp", path)
    fsync_directory(os.path.dirname(path))


def read_counter(files):
    try:
        with open(files.counter, encoding="utf-8") as f:
            return int(f.read())
    except FileNotFoundError:
        return 0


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


def queue(files, message):
    """Makes `message` a file of the inbox under the next name (the model's
    Begin, SeqLock, Claim, Store and Link); returns the name."""
    os.makedirs(files.inbox, exist_ok=True)
    # An unnamed file (man 2 open, O_TMPFILE): a call that dies before the
    # link leaves nothing to clean.
    unnamed = os.open(files.inbox, os.O_TMPFILE | os.O_WRONLY, 0o600)
    try:
        with open(unnamed, "wb", closefd=False) as f:
            f.write(message.encode("utf-8", "surrogateescape"))
        os.fsync(unnamed)
        # Only sends take the sequence lock, each for a claim, a store and a
        # link that wait on no lock or process (README, "Decisions").
        sequence = os.open(files.seq_lock, os.O_RDWR | os.O_CREAT, 0o600)
        try:
            fcntl.flock(sequence, fcntl.LOCK_EX)
            name = f"{read_counter(files) + 1:020d}"
            # The counter is stored before the link: a send that dies between
            # them leaves a gap, never a name given twice.
            write_durably(files.counter, name + "\n")
            inbox = os.open(files.inbox, os.O_RDONLY | os.O_DIRECTORY)
            try:
                # A dst_dir_fd makes os.link call linkat(2), and
                # follow_symlinks=True passes AT_SYMLINK_FOLLOW: the link of
                # an O_TMPFILE file through /proc/self/fd (man 2 open).
                os.link(f"/proc/self/fd/{unnamed}", name, dst_dir_fd=inbox,
                        follow_symlinks=True)
            except FileExistsError:
                raise ValueError(
                    f"inbox name {name} exists: a name given twice by the "
                    f"counter {files.counter}, a bug; not retried") from None
            else:
                os.fsync(inbox)
            finally:
                os.close(inbox)
        finally:
            os.close(sequence)
    finally:
        os.close(unnamed)
    return name


def try_lock(files):
    """The session lock, flock(LOCK_EX | LOCK_NB): its descriptor, or None
    while a drainer (or a send about to start one) holds it."""
    fd = os.open(files.lock, os.O_RDWR | os.O_CREAT, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        os.close(fd)
        return None
    return fd


def waiting(files):
    """Whether a message waits that a drainer can read: a message of the
    inbox or a notice of STATE.pending.jsonl. A stray file of the inbox or
    a pending file that cannot be read is no message: a drainer would only
    report it again."""
    try:
        if any(NAME.fullmatch(entry) for entry in os.listdir(files.inbox)):
            return True
    except FileNotFoundError:
        pass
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
    log = os.open(files.log, os.O_WRONLY | os.O_APPEND | os.O_CREAT, 0o600)
    try:
        return subprocess.Popen(
            [sys.executable, "-I", os.path.abspath(__file__), files.state,
             "--drain-fd", str(lock), "--opencode-bin", bins["opencode"],
             "--claude-bin", bins["claude"], "--agy-bin", bins["agy"]],
            stdin=subprocess.DEVNULL, stdout=log, stderr=log,
            pass_fds=(lock,), start_new_session=True, env=environ)
    finally:
        os.close(log)


def listing(files, reported):
    """The names of the inbox's messages that may be read now, in order.

    os.listdir reads the directory with readdir(3), which may take several
    getdents64(2) calls for a backlog, and a name linked during the listing
    may or may not be in it (os.listdir: "If a file is removed from or added
    to the directory during the call of this function, whether a name for
    that file be included is unspecified"). Only the drainer deletes, so
    every name linked before the listing began is in it. The counter is read
    first: names up to it were linked before it was read (each is linked
    before the next is claimed, under the sequence lock), or are the one
    being linked; a name above it was claimed during the listing and waits
    for the next. So the batch is a prefix of the names in their order, the
    atomic listing of the README ("What it does not cover", readdir).
    """
    bound = read_counter(files)
    try:
        entries = os.listdir(files.inbox)
    except FileNotFoundError:
        return []
    names = []
    for entry in entries:
        if not NAME.fullmatch(entry):
            report(f"{entry!r} in {files.inbox} is no message name; ignored",
                   reported)
        elif int(entry) <= bound:
            names.append(entry)
    return sorted(names)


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


def drain(files, lock, environ, bins):
    """The drainer: runs turns while it holds the session lock `lock`, then
    releases it and lists once more (the model's Release, Recheck and
    Retry)."""
    unread = set()
    reported = set()
    while lock is not None:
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
        old_mark = read_mark(files)
        write_durably(files.mark, "".join(key + "\n" for key in sorted(keys)))
        if not run_batch(files, environ, bins, names, legacy,
                         keys & old_mark):
            unread |= keys


def prompt_of(files, names, legacy, repeated):
    """One block per message: its id and its text (README, answer 6)."""
    blocks = [(f"pending-{i}", LEGACY in repeated, text)
              for i, text in enumerate(legacy or (), 1)]
    for name in names:
        with open(os.path.join(files.inbox, name), encoding="utf-8",
                  errors="surrogateescape") as f:
            blocks.append((str(int(name)), name in repeated, f.read()))
    return "\n\n".join(
        f"message {key}{' ' + MAY_REPEAT if repeat else ''}:\n{text}"
        for key, repeat, text in blocks)


def ack(files, names, legacy):
    """Deletes the batch and clears the mark (the model's Ack and Clear)."""
    for name in names:
        os.unlink(os.path.join(files.inbox, name))
    fsync_directory(files.inbox)
    if legacy:
        # The version before the inbox wrote the file only under a blocking
        # flock of STATE.lock, the session lock this drainer has held since
        # it read the file: no notice was added in between.
        os.unlink(files.pending)
    os.unlink(files.mark)
    fsync_directory(files.directory)


def run_batch(files, environ, bins, names, legacy, repeated):
    """One turn with every listed message; returns whether it read them."""
    ids = [f"pending-{i}" for i in range(1, len(legacy or ()) + 1)]
    ids += [str(int(name)) for name in names]

    kept = "kept in the inbox for the next turn"

    def failed(error, fate):
        report(f"message(s) {', '.join(ids)}: {error}; {fate}")

    with open(files.state, encoding="utf-8") as f:
        state = json.load(f)
    backend = state.setdefault("backend", "opencode")
    turn = Turn(files, state, environ, bins)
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
    result = turn.run(prompt_of(files, names, legacy, repeated),
                      state["session"], lambda: ack(files, names, legacy))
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

    def run(self, prompt, session, on_read):
        """Runs one turn; calls on_read once the CLI has read the prompt."""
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
                cli = self.start(cmd, given, errors)
            except (OSError, subprocess.SubprocessError) as e:
                result.error = str(e)
                return result
            with cli:
                with open(self.files.turns, "a",
                          encoding="utf-8") as record:
                    for line in cli.stdout:
                        record.write(line)
                        result.output += line
                        event = parse(line)
                        if event is None:
                            continue
                        result.events.append(event)
                        if on_read and not result.read and is_read(event):
                            self.acknowledge(result, on_read)
                # A CLI may close its stdout and write its error after, so
                # the error is read once the CLI has exited.
                cli.wait()
            errors.seek(0)
            stderr = errors.read().decode("utf-8", "replace")
        if stderr:
            with open(self.files.turns, "a", encoding="utf-8") as record:
                record.write(stderr)
        result.error = foreman.coordinator_error(self.backend, result.events)
        if cli.returncode:
            result.error = (f"{self.backend} exited {cli.returncode}: "
                            f"{stderr} {result.output}")
        if on_read and not result.read and not result.error:
            # A turn that ended well has read its prompt; for opencode this
            # is the read (read_event).
            self.acknowledge(result, on_read)
        return result

    @staticmethod
    def acknowledge(result, on_read):
        """Calls on_read, the ack, once. An ack that fails is kept in
        result.ack_error: the turn runs on, since its CLI has read the
        prompt, and the drainer reports it after the turn."""
        result.read = True
        try:
            on_read()
        except OSError as e:
            result.ack_error = e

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


def main(argv, environ=os.environ):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("state_file")
    parser.add_argument(
        "message", nargs="?",
        help="omitted, the call only sweeps: it starts a drainer if "
        "messages wait and none runs")
    parser.add_argument("--lane")
    parser.add_argument("--model")
    parser.add_argument(
        "--backend", choices=("auto",) + BACKENDS, default=None,
        help="the CLI of a new coordinator; auto picks it from the model "
        "name as foreman.py does")
    parser.add_argument("--opencode-bin", default="opencode")
    parser.add_argument("--claude-bin", default="claude")
    parser.add_argument("--agy-bin", default="agy")
    parser.add_argument(
        "--drain-fd", type=int,
        help="run as the drainer that holds the session lock on this "
        "descriptor (what a call starts)")
    args = parser.parse_args(argv)
    files = Files(args.state_file)
    bins = {"opencode": args.opencode_bin, "claude": args.claude_bin,
            "agy": args.agy_bin}
    if args.drain_fd is not None:
        drain(files, args.drain_fd, environ, bins)
        return 0
    status = 0
    if args.message is not None:
        try:
            configure(files, args.lane, args.model, args.backend)
            queue(files, args.message)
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
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
