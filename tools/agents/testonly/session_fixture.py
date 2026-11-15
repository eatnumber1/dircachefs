# SPDX-License-Identifier: MIT
"""What the tests of foreman_session.py share: a fake coordinator CLI, the
hold of a turn on fifos, and the wait for a recipient's inbox to go quiet.

The design is formal/README-foreman-inbox.md; the files of a recipient STATE
are the ones foreman_session.py's docstring lists (STATE.inbox, STATE.lock,
STATE.turn, STATE.mark, STATE.drain.log).
"""

import ast
import atexit
import ctypes
import fcntl
import json
import os
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import threading

import liveness_scan
import python_script

# A hang guard, not a measurement: a wait that passes it says the thing waited
# for never came. A send and a turn of the fake take milliseconds.
HANG_GUARD_SECONDS = 60

# include/uapi/linux/inotify.h (~/Sources/linux, v6.8): IN_CLOEXEC is
# O_CLOEXEC.
IN_CLOSE_WRITE = 0x00000008
IN_CLOEXEC = os.O_CLOEXEC
# man 7 inotify: struct inotify_event is int wd, then uint32_t mask, cookie
# and len, then the name.
INOTIFY_EVENT = "iIII"
# man 7 inotify: "a buffer of size sizeof(struct inotify_event) + NAME_MAX + 1
# will be sufficient to read at least one event"; NAME_MAX is 255
# (include/uapi/linux/limits.h).
INOTIFY_READ_SIZE = struct.calcsize(INOTIFY_EVENT) + 255 + 1
# man 3 dlopen: a NULL filename's handle finds the C library's functions.
LIBC = ctypes.CDLL(None, use_errno=True)

# The fake coordinator of make_fake; KIND is claude, agy or opencode.
FAKE_CLI = r'''import json, os, queue, signal, sys, threading
# __file__ is NAME.py of the fake NAME (python_script.py).
me = os.path.splitext(os.path.abspath(__file__))[0]
kind = "KIND"
lines = queue.Queue()
eof = threading.Event()
if kind == "claude":
    # claude reads user messages from stdin as they come, also while a turn
    # runs: a thread takes each line, notes it in NAME.recv at once and
    # queues it for the turns.
    def pump():
        for line in sys.stdin:
            with open(me + ".recv", "a", encoding="utf-8") as f:
                f.write(line)
            lines.put(line)
        eof.set()
        lines.put(None)
    threading.Thread(target=pump, daemon=True).start()
    raw = lines.get()
else:
    raw = sys.stdin.read()
text = raw if kind == "opencode" else json.loads(raw)["message"]["content"]
mode = "ok"
if os.path.exists(me + ".mode"):
    with open(me + ".mode", encoding="utf-8") as f:
        mode = f.read().strip()
state = os.environ.get("DCFS_DISPATCHER_STATE")
saved = None
if state:
    with open(state, encoding="utf-8") as f:
        saved = json.load(f).get("session")
with open(me + ".log", "a", encoding="utf-8") as f:
    f.write(json.dumps({
        "argv": sys.argv[1:], "text": text, "pid": os.getpid(),
        "ppid": os.getppid(), "sid": os.getsid(0), "cwd": os.getcwd(),
        "dispatcher": os.environ.get("DCFS_DISPATCHER"), "state": state,
        "saved_session": saved}) + "\n")


def hold():
    if not os.path.exists(me + ".ready"):
        return
    with open(me + ".ready", "w", encoding="utf-8") as f:
        f.write(str(os.getpid()) + "\n")
    with open(me + ".release", encoding="utf-8") as f:
        f.read()
    os.unlink(me + ".ready")
    os.unlink(me + ".release")


def emit(event):
    print(json.dumps(event), flush=True)


if mode == "fail":
    sys.stderr.write("login expired\n")
    sys.exit(1)
if mode == "kill":
    hold()
    os.kill(os.getppid(), signal.SIGKILL)
    with open(me + ".never", encoding="utf-8") as f:
        f.read()
    sys.exit(3)
quota = mode == "quota"
deny = mode == "deny"
# bash_guard refuses a Bash call with a message that names the permitted
# alternative (a comply refusal); "complymix" adds a real denial to it.
comply = mode in ("comply", "complymix")
if kind == "claude":
    if mode != "noid":
        emit({"type": "system", "subtype": "init", "session_id": "sess-1"})
    if mode == "unmark":
        os.unlink(state + ".mark")
    if "--replay-user-messages" in sys.argv:
        emit({"type": "user", "message": {"role": "user", "content": text}})
    if mode == "rawout":
        sys.stdout.write("no newline")
        sys.stdout.flush()
        sys.exit(0)
    if mode == "rawevent":
        sys.stdout.write(json.dumps({"type": "assistant"}))
        sys.stdout.flush()
        sys.exit(0)
    if mode == "rawerr":
        sys.stderr.write("no newline")
        sys.exit(1)
    if mode == "lateerr":
        devnull = os.open(os.devnull, os.O_WRONLY)
        os.dup2(devnull, 1)
        hold()
        sys.stderr.write("late error\n")
        sys.exit(1)
    hold()
    denials = [{"tool_name": "Bash", "tool_input": {
        "command": "rm -rf x"}}] if deny else []
    if comply:
        # The shape of a real turns.jsonl: the refusal is the text of an
        # is_error tool_result; the result's permission_denials name the
        # call only (tool_name, tool_use_id, tool_input).
        emit({"type": "user", "message": {"role": "user", "content": [{
            "type": "tool_result", "is_error": True,
            "tool_use_id": "toolu_c1", "content": "PreToolUse:Bash hook "
            "error: [bash_guard.py]: bash_guard: refused "
            "(rule-no-direct-test-run, see "
            "docs/rules/process/no-direct-test-run.md): `python3` runs a "
            "test. Fix: run it with bazel test.\n"}]}})
        denials = [{"tool_name": "Bash", "tool_use_id": "toolu_c1",
                    "tool_input": {"command": "python3 x_test.py"}}]
        if mode == "complymix":
            denials.append({"tool_name": "Write", "tool_use_id": "toolu_h1",
                            "tool_input": {"file_path": "/etc/x"}})
    if mode == "wake":
        # The turn schedules a wakeup, as a coordinator ends a turn with
        # ScheduleWakeup (tests t1 and t2 of
        # docs/plan/notes/foreman-session-design-2026-11-01.md): the CLI
        # then stays alive while its stdin is open.
        emit({"type": "assistant", "message": {"role": "assistant",
              "content": [{"type": "tool_use", "id": "toolu_1",
                           "name": "ScheduleWakeup",
                           "input": {"delaySeconds": 60}}]}})
    emit({"type": "result", "subtype": "success", "is_error": quota,
          "result": "quota exceeded" if quota else "waiting",
          "permission_denials": denials})
    if mode == "wake":
        # Tells a test that the first result is out.
        with open(me + ".idle", "w", encoding="utf-8") as f:
            f.write("idle\n")
    # The next user message of the stream: logged, replayed, answered; the
    # CLI exits when stdin ends.
    while not quota:
        line = lines.get()
        if line is None:
            break
        text = json.loads(line)["message"]["content"]
        with open(me + ".log", "a", encoding="utf-8") as f:
            f.write(json.dumps({
                "argv": sys.argv[1:], "text": text, "pid": os.getpid(),
                "ppid": os.getppid(), "sid": os.getsid(0),
                "cwd": os.getcwd(), "dispatcher": None, "state": state,
                "saved_session": saved}) + "\n")
        if mode != "noecho":
            emit({"type": "user",
                  "message": {"role": "user", "content": text}})
        emit({"type": "result", "subtype": "success", "is_error": False,
              "result": "waiting", "permission_denials": []})
        if mode == "wake":
            # The held wakeup fires after the message turn, if stdin is
            # still open: a turn that no message started, which schedules
            # nothing. A real CLI whose stdin ended goes on looping on a
            # ScheduleWakeup; this fake records the drop to show it.
            if eof.is_set():
                with open(me + ".dropped", "w", encoding="utf-8") as f:
                    f.write("dropped\n")
                break
            emit({"type": "result", "subtype": "success",
                  "is_error": False, "result": "woken",
                  "permission_denials": []})
            with open(me + ".fired", "w", encoding="utf-8") as f:
                f.write("fired\n")
elif kind == "agy":
    if mode != "noid":
        emit({"event": "init", "conversation_id": "conv-1", "init": {}})
    emit({"event": "step_update", "step_update": {
        "step_type": "user_input", "state": "DONE"}})
    hold()
    emit({"event": "result", "result": {
        "status": "ERROR" if quota or deny else "SUCCESS",
        "response": "quota exceeded" if quota else
                    "permission denied: Bash" if deny else "ok"}})
else:
    session = {} if mode == "noid" else {"sessionID": "ses-1"}
    emit(dict(session, type="step_start"))
    hold()
    if quota:
        emit({"type": "error", "error": {
            "type": "ProviderError", "message": "quota exceeded"}})
    else:
        emit(dict(session, type="text", part={"text": "waiting"}))
if mode == "badexit":
    sys.exit(1)
'''

# What each backend calls its session in a saved state, the fake's id.
SESSIONS = {"claude": "sess-1", "agy": "conv-1", "opencode": "ses-1"}
MODELS = {"claude": "sonnet", "agy": "gemini-3.8-flash-medium",
          "opencode": "opencode/free-model"}

def _copy_of_the_code_under_test(agents=None, temp=None):
    """The repository's layout, in part, copied outside every lane:
    tools/agents/foreman_session.py with the sibling modules it imports,
    admission.py (the default admission) with the modules it imports, the
    config beside them and docs/plan/efforts/README.md: what the code reads
    relative to its own place, and falls back from silently when it is
    missing. A send's
    drainer re-executes the main checkout's copy of the script it runs from
    a lane (foreman_session.main_script), so a change on main failed the
    tests of every other tree (F967); a copy that is no lane's file is its
    own main. A module either script imports at its top level that the
    runfiles lack is an error."""
    agents = agents or os.path.dirname(os.path.dirname(
        os.path.abspath(__file__)))
    root = os.path.dirname(os.path.dirname(agents))
    # TMPDIR may name a directory in a lane (foreman.worker_env), or the
    # lane itself, which main_copy leaves as it is: a path below it is
    # tried, as the copy's own would be.
    temp = temp or tempfile.gettempdir()
    outside = None if liveness_scan.main_copy(os.path.join(
        temp, "session_code")) == os.path.realpath(os.path.join(
            temp, "session_code")) else "/tmp"
    copy = tempfile.mkdtemp(prefix="session_code_", dir=outside or temp)
    atexit.register(shutil.rmtree, copy, ignore_errors=True)
    modules = set()
    for name in ("foreman_session.py", "admission.py"):
        if not os.path.exists(os.path.join(agents, name)):
            raise RuntimeError(f"{name} is not in the runfiles of "
                               "session_fixture")
        modules.update(liveness_scan.imported_modules(
            os.path.join(agents, name)))
    for path in sorted(modules):
        with open(path, encoding="utf-8") as f:
            tree = ast.parse(f.read())
        for imported in {
                alias.name.split(".")[0]
                for node in tree.body if isinstance(node, ast.Import)
                for alias in node.names} | {
                node.module.split(".")[0]
                for node in tree.body
                if isinstance(node, ast.ImportFrom) and node.level == 0 and
                node.module}:
            if (imported not in sys.stdlib_module_names and
                    not os.path.exists(os.path.join(agents,
                                                    imported + ".py"))):
                raise RuntimeError(
                    f"{os.path.basename(path)} imports {imported}, which "
                    "the runfiles of session_fixture lack")
    here = os.path.join(copy, "tools", "agents")
    os.makedirs(os.path.join(here, "config"))
    for path in modules:
        shutil.copy(path, here)
    for name in sorted(os.listdir(os.path.join(agents, "config"))):
        shutil.copy(os.path.join(agents, "config", name),
                    os.path.join(here, "config"))
    os.makedirs(os.path.join(copy, "docs", "plan", "efforts"))
    shutil.copy(os.path.join(root, "docs", "plan", "efforts", "README.md"),
                os.path.join(copy, "docs", "plan", "efforts"))
    script = os.path.join(here, "foreman_session.py")
    assert liveness_scan.main_copy(script) == os.path.realpath(script), script
    return script


SESSION_PY = _copy_of_the_code_under_test()


def make_fake(path, kind):
    """Installs the fake CLI of `kind` at `path`; returns `path`.

    It logs each call (calls), then acts by the file NAME.mode (set_mode):
      ok (no file): the session event, the read event and a result;
      fail: "login expired" on stderr and exit 1, before any event;
      quota: the session and read events, then the CLI's error;
      deny (claude, agy): the same, the error a refused tool call;
      badexit: every event of ok, then exit 1;
      noid: ok without the event that names the session;
      kill: waits for the release (below), kills its parent (the drainer)
        and waits on NAME.never, which only a failed test's cleanup opens;
      unmark (claude): deletes STATE.mark before its read event, so the
        drainer's ack fails;
      wake (claude): the first turn calls ScheduleWakeup before its result
        and writes NAME.idle after it; later turns call no tool;
      noecho (claude): a streamed line is logged and answered but not
        replayed;
      rawout (claude): after its first event writes "no newline" without a
        newline, closes and exits 0;
      rawevent (claude): after its first event writes an event without a
        newline, closes and exits 0;
      rawerr (claude): after its first event writes "no newline" on stderr
        without a newline and exits 1;
      lateerr (claude): after its read event closes its stdout, waits for
        the release, then writes "late error" on stderr and exits 1.
    A claude fake reads stdin as a stream: each line it reads is also
    appended to NAME.recv at once, and after its first result it answers
    each further line (a call in the log, a replay, a result) until stdin
    ends.
    With the fifos NAME.ready and NAME.release (hold_next_turn), a turn
    writes its pid to the first and waits for the second, after its read
    event, then removes both.
    """
    return python_script.write_python_script(
        path, FAKE_CLI.replace("KIND", kind))


def calls(fake):
    """The calls the fake logged, oldest first."""
    try:
        with open(fake + ".log", encoding="utf-8") as f:
            return [json.loads(line) for line in f]
    except FileNotFoundError:
        return []


def received(fake):
    """The stdin lines a claude fake has read, oldest first."""
    try:
        with open(fake + ".recv", encoding="utf-8") as f:
            return f.read().splitlines()
    except FileNotFoundError:
        return []


def set_mode(fake, mode):
    with open(fake + ".mode", "w", encoding="utf-8") as f:
        f.write(mode)


def save_state(state, lane, kind, session=True):
    """Writes the state of a coordinator of `kind`, with its session."""
    saved = {"lane": lane, "model": MODELS[kind], "backend": kind}
    if session:
        saved["session"] = SESSIONS[kind]
    with open(state, "w", encoding="utf-8") as f:
        json.dump(saved, f)


def session_argv(state, fake, *rest):
    """foreman_session.py STATE [MESSAGE] with `fake` as every CLI."""
    return [sys.executable, "-I", SESSION_PY, state, *rest,
            "--claude-bin", fake, "--agy-bin", fake, "--opencode-bin", fake]


def hold_next_turn(fake):
    os.mkfifo(fake + ".ready")
    os.mkfifo(fake + ".release")


def wait_held(test, fake):
    """Waits for a held turn to start; returns the pid of its CLI."""
    pid = []

    def read():
        with open(fake + ".ready", encoding="utf-8") as f:
            pid.append(int(f.read()))

    reader = threading.Thread(target=read, daemon=True)
    reader.start()
    reader.join(HANG_GUARD_SECONDS)
    test.assertFalse(reader.is_alive(), "the turn never started")
    return pid[0]


def release_turn(fake):
    with open(fake + ".release", "w", encoding="utf-8") as f:
        f.write("go\n")


def unblock(fake):
    """Lets a fake that a failed test left waiting on a fifo go on."""
    for name, flags in ((".ready", os.O_RDONLY), (".release", os.O_WRONLY),
                        (".never", os.O_WRONLY)):
        try:
            os.close(os.open(fake + name, flags | os.O_NONBLOCK))
        except OSError:
            pass


def inbox_names(state):
    try:
        return sorted(os.listdir(state + ".inbox"))
    except FileNotFoundError:
        return []


def inbox_texts(state):
    texts = []
    for name in inbox_names(state):
        with open(os.path.join(state + ".inbox", name),
                  encoding="utf-8") as f:
            texts.append(f.read())
    return texts


def watch_closes(test, directory):
    """An inotify descriptor (man 7 inotify) that reports each close of a
    file of `directory` that was open for writing (IN_CLOSE_WRITE)."""
    watch = LIBC.inotify_init1(IN_CLOEXEC)
    if watch < 0:
        raise OSError(ctypes.get_errno(), "inotify_init1")
    test.addCleanup(os.close, watch)
    if LIBC.inotify_add_watch(watch, os.fsencode(directory),
                              IN_CLOSE_WRITE) < 0:
        raise OSError(ctypes.get_errno(), "inotify_add_watch", directory)
    return watch


def wait_closed(test, watch, name):
    """Waits until the watch reports a close of `name`, a file of its
    directory. A read(2) returns whole events: a struct inotify_event, then
    the `len` bytes of the name, null-padded (man 7 inotify)."""
    while True:
        ready, _, _ = select.select([watch], [], [], HANG_GUARD_SECONDS)
        test.assertTrue(ready, f"{name} was never closed")
        events = os.read(watch, INOTIFY_READ_SIZE)
        offset = 0
        while offset < len(events):
            _, _, _, length = struct.unpack_from(INOTIFY_EVENT, events,
                                                 offset)
            offset += struct.calcsize(INOTIFY_EVENT)
            closed = events[offset:offset + length].rstrip(b"\0")
            offset += length
            if closed == os.fsencode(name):
                return


def drain_log(state):
    try:
        with open(state + ".drain.log", encoding="utf-8") as f:
            return f.read()
    except FileNotFoundError:
        return ""


def wait_drained(state, sweep=None, environ=None):
    """Waits until no drainer holds STATE.lock; call it when every send
    has returned. A drainer releases the lock only on an empty listing (or
    one of messages its turns left unread), and then lists once more.

    A message linked after a drainer's last listing is read by that
    drainer's second listing, which tries the lock again: a try that this
    wait's own hold of the lock makes fail. `sweep`, the argv of a
    foreman_session.py call without a message, is run when messages are
    left once the lock is held, and the wait is made once more.
    """
    fd = os.open(state + ".lock", os.O_RDWR | os.O_CREAT, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        if sweep is None or not inbox_names(state):
            return
        fcntl.flock(fd, fcntl.LOCK_UN)
        subprocess.run(sweep, check=True, env=environ)
        fcntl.flock(fd, fcntl.LOCK_EX)
    finally:
        os.close(fd)
