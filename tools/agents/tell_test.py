# SPDX-License-Identifier: MIT
"""Tests for tell: a foreman's name to its inbox, from the table of
docs/plan/efforts/README.md."""

import contextlib
import fcntl
import io
import json
import os
import select
import subprocess
import sys
import tempfile
import threading
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import foreman_session
import inbox
import tell
import wake_orchestrator

README = """# Efforts and backlogs

| Effort | Foreman |
|---|---|
| tooling | Hopper (was foreman-5) |
| observability | Lamport (was foreman-11) |
| dedup | Milner (was foreman-12; starts after 2026-11-06) |
| inbox | Erlang (foreman-20) |

## Backlogs (no foreman yet)

| Backlog | Note |
|---|---|
| product | none until the product moratorium (F297) exits with the P6 trial |
"""

# include/uapi/linux/inotify.h (Linux v6.8): a name unlinked from the
# watched directory.
IN_DELETE = 0x00000200
# A hook payload with no session_id.
ABSENT = object()
# The settings the harness reads.
SETTINGS = ".claude/settings.json"
# The live reader's hooks (F1299), which .claude/settings.json holds.
LIVE_HOOKS = "docs/plan/notes/live-reader-hooks-2026-12-01/hooks.json"


class TellTest(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.efforts = os.path.join(temp.name, "README.md")
        with open(self.efforts, "w", encoding="utf-8") as f:
            f.write(README)
        self.log = os.path.join(temp.name, "calls.log")
        self.script = os.path.join(temp.name, "fake_session.py")
        with open(self.script, "w", encoding="utf-8") as f:
            f.write("import json, sys\n"
                    "open(%r, 'a').write(json.dumps(sys.argv[1:]) + '\\n')\n"
                    % self.log)
        self.state = os.path.join(temp.name, "state")
        # Stands for Main's drainer (wake_orchestrator.py --drain-fd): records
        # its arguments and which of the foreman's routing variables it was
        # started with, then blocks on a FIFO until the test releases it, a
        # send that has not ended.
        self.wake_log = os.path.join(temp.name, "wake.log")
        self.fifo = os.path.join(temp.name, "release")
        os.mkfifo(self.fifo)
        self.wake_script = os.path.join(temp.name, "fake_wake.py")
        with open(self.wake_script, "w", encoding="utf-8") as f:
            f.write("import json, os, sys\n"
                    "open(%r, 'a').write(json.dumps([sys.argv[1:], [k for k in"
                    " ('DCFS_DISPATCHER', 'DCFS_DISPATCHER_STATE', 'KEEP') if"
                    " k in os.environ]]) + '\\n')\n"
                    "open(%r).read()\n" % (self.wake_log, self.fifo))
        # The drainers tell started: real children, released and reaped at
        # the end of each test.
        self.drainers = []
        self.streams = []
        self.addCleanup(self.release_drainers)

    def tell(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = tell.main(
            ["--efforts", self.efforts, "--state-dir", self.state,
             "--session-cmd", "%s %s" % (sys.executable, self.script), *argv],
            out, err)
        return code, out.getvalue(), err.getvalue()

    def popen(self, argv, **kwargs):
        """subprocess.Popen, recording each drainer and how it was started.
        A wait on it with a bound is a TypeError: no `timeout`. The file
        behind each standard stream given as a descriptor is read now, while
        the caller still holds it open (man 5 proc, /proc/pid/fd), into
        self.streams."""
        self.streams.append({
            stream: os.readlink(f"/proc/self/fd/{kwargs[stream]}")
            for stream in ("stdin", "stdout", "stderr")
            if isinstance(kwargs.get(stream), int) and kwargs[stream] >= 0})
        child = subprocess.Popen(argv, **kwargs)
        self.drainers.append((child, kwargs))
        return child

    def release_drainers(self):
        for child, _ in self.drainers:
            if child.poll() is None:
                # Opening the FIFO to write waits for the drainer to open it
                # to read (man 7 fifo: "opening the FIFO blocks until the
                # other end is opened also"); closing it ends that read with
                # end-of-file (man 7 pipe).
                with open(self.fifo, "w"):
                    pass
            child.wait()

    def tell_main(self, environ, *argv, popen=None):
        out, err = io.StringIO(), io.StringIO()
        code = tell.main(
            ["--efforts", self.efforts, "--state-dir", self.state,
             "--session-cmd", "%s %s" % (sys.executable, self.script),
             "--wake-cmd", "%s %s" % (sys.executable, self.wake_script),
             *argv], out, err, environ, popen=popen or self.popen)
        return code, out.getvalue(), err.getvalue()

    def queued(self):
        """The texts of Main's inbox, in order (main.inbox/ in the state
        directory, beside the wake log)."""
        inbox = os.path.join(self.state, "main.inbox")
        if not os.path.isdir(inbox):
            return []
        texts = []
        for name in sorted(os.listdir(inbox)):
            with open(os.path.join(inbox, name), encoding="utf-8") as f:
                texts.append(f.read())
        return texts

    def wake_calls(self):
        """What each drainer recorded, once all are released."""
        self.release_drainers()
        if not os.path.exists(self.wake_log):
            return []
        with open(self.wake_log, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def calls(self):
        if not os.path.exists(self.log):
            return []
        with open(self.log, encoding="utf-8") as f:
            return [line.strip() for line in f]

    def test_the_foremen_are_the_rows_of_the_first_table(self):
        self.assertEqual(
            tell.foremen(README),
            {"hopper": 5, "lamport": 11, "milner": 12, "erlang": 20})

    def test_a_foreman_session_basename_gives_its_foreman_number(self):
        self.assertEqual(tell.foreman_number("foreman-11.session.json"),
                         "11")

    def test_a_basename_without_a_foreman_number_gives_none(self):
        self.assertIsNone(tell.foreman_number("the-session.json"))

    def test_a_name_queues_the_message_in_that_foremans_session(self):
        code, out, err = self.tell("Lamport", "please look at F430")

        self.assertEqual((code, err), (0, ""))
        call, = self.calls()
        self.assertEqual(
            call, '["%s/foreman-11.session.json", "--", '
            '"please look at F430"]' % self.state)

    def test_deciding_is_passed_on_before_the_message(self):
        # A land order, a verdict or a gate grant must pass admission as a
        # deciding job, or a refusal defers it and the land stalls (F531).
        self.assertEqual(
            self.tell("Lamport", "--deciding", "land X")[0], 0)
        call, = self.calls()
        self.assertEqual(
            call, '["--deciding", "%s/foreman-11.session.json", "--", '
            '"land X"]' % self.state)
        parsed = foreman_session.parse_args(json.loads(call))
        self.assertEqual((parsed.deciding, parsed.message),
                         (True, "land X"))

    def test_outage_names_its_row_in_a_work_claim(self):
        # F998: the message's work, and the runs its turn starts, carry an
        # outage claim, which admission exempts from the burn controls while
        # the row is open.
        self.assertEqual(
            self.tell("Lamport", "--outage", "F995", "fix it")[0], 0)
        call, = self.calls()
        parsed = foreman_session.parse_args(json.loads(call))
        self.assertEqual(parsed.message, "fix it")
        self.assertEqual(json.loads(parsed.work_claims),
                         [{"owner": "outage:F995", "priority": 1,
                           "outage": "F995"}])

    def test_outage_scope_is_written_into_the_claim(self):
        # F1107: a coordinator-scoped outage covers every run of the turn.
        for scope in ("row", "coordinator"):
            with self.subTest(scope=scope):
                self.assertEqual(self.tell(
                    "Lamport", "--outage", "F995", "--outage-scope", scope,
                    "fix it")[0], 0)
                parsed = foreman_session.parse_args(
                    json.loads(self.calls()[-1]))
                self.assertEqual(
                    json.loads(parsed.work_claims)[0]["scope"], scope)

    def test_outage_scope_needs_an_outage_and_a_known_scope(self):
        for argv, why in (
                (("--outage-scope", "coordinator"), "needs --outage"),
                (("--outage", "F995", "--outage-scope", "lane"),
                 "invalid choice")):
            with self.subTest(argv=argv):
                err = io.StringIO()
                with contextlib.redirect_stderr(err), \
                        self.assertRaises(SystemExit):
                    self.tell("Lamport", *argv, "fix it")
                self.assertIn(why, err.getvalue())
                self.assertEqual(self.calls(), [])

    def test_outage_must_name_a_row(self):
        code, _, err = self.tell("Lamport", "--outage", "soon", "fix it")
        self.assertEqual(code, 2)
        self.assertIn("F", err)
        self.assertEqual(self.calls(), [])

    def test_the_old_number_names_the_foreman_too(self):
        self.assertEqual(self.tell("foreman-5", "hi")[0], 0)
        self.assertIn("foreman-5.session.json", self.calls()[0])

    def test_an_unknown_name_is_refused_and_the_valid_ones_listed(self):
        code, out, err = self.tell("Nobody", "hi")

        self.assertEqual(code, 2)
        self.assertEqual(self.calls(), [])
        for name in ("Hopper", "Lamport", "Milner"):
            self.assertIn(name, err)

    def test_a_failed_send_fails_the_tell(self):
        with open(self.script, "w", encoding="utf-8") as f:
            f.write("import sys\nsys.exit(3)\n")

        self.assertEqual(self.tell("Hopper", "hi")[0], 3)

    def test_a_message_that_starts_with_a_dash_is_queued_whole(self):
        self.assertEqual(self.tell("Hopper", "--", "-h")[0], 0)
        self.assertIn('"--", "-h"]', self.calls()[0])

    def test_every_row_of_the_real_table_is_reachable(self):
        with open(tell.DEFAULT_EFFORTS, encoding="utf-8") as f:
            text = f.read()
        table = tell.foremen(text)
        rows = [line for line in text.splitlines()
                if line.startswith("|") and "foreman-" in line]
        self.assertEqual(len(table), len(rows))
        self.assertIn("church", table)

    # F1299: an interactive coordinator's inbox is read by its live
    # session's hooks (tell.py --hook), so tell queues for it as for a
    # headless one and says who reads the message: exit 0 when the session
    # is woken or reads it at the end of its turn, 4 when nothing wakes it.

    def live(self, number=5, session="S1", mode="interactive"):
        """A coordinator's session file, marked `mode`, naming `session`
        (ABSENT: none); its path."""
        os.makedirs(self.state, exist_ok=True)
        path = os.path.join(self.state, "foreman-%d.session.json" % number)
        state = {"lane": "/x", "model": "opus", "backend": "claude",
                 "mode": mode}
        if session is not ABSENT:
            state["session"] = session
        with open(path, "w", encoding="utf-8") as f:
            json.dump(state, f)
        return path

    def hold(self, path):
        """Holds flock(LOCK_EX) on `path` until the test ends, as a running
        drainer does on STATE.lock."""
        fd = os.open(path, os.O_RDWR | os.O_CREAT, 0o600)
        self.addCleanup(os.close, fd)
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)

    def hold_watch(self, state):
        """Holds the watcher's lock on STATE.watch until the test ends, as a
        running watcher does."""
        fd = os.open(state + ".watch", os.O_RDWR | os.O_CREAT, 0o600)
        self.addCleanup(os.close, fd)
        tell.lock_watch(fd)

    def cli(self):
        """A live process standing for a second Claude Code CLI, ended with
        the test: its pid."""
        child = subprocess.Popen([sys.executable, "-c",
                                  "import sys; sys.stdin.read()"],
                                 stdin=subprocess.PIPE)
        self.addCleanup(child.wait)
        self.addCleanup(child.stdin.close)
        return child.pid

    def dead_pid(self):
        child = subprocess.Popen([sys.executable, "-c", "pass"])
        child.wait()
        return child.pid

    def hook(self, event, session="S1", cli=None, stdin=None, seconds=0,
             **payload):
        """Runs `tell.py --hook EVENT` on the payload a Claude Code hook
        gets, with `session` as its session_id (ABSENT: none)."""
        out, err = io.StringIO(), io.StringIO()
        if session is not ABSENT:
            payload["session_id"] = session
        code = tell.main(
            ["--hook", event, "--state-dir", self.state, "--efforts",
             self.efforts, "--cli-pid", str(cli or os.getpid()),
             *(["--watch-seconds", str(seconds)] if event == "watch"
               else [])],
            out, err, stdin=stdin or io.StringIO(json.dumps(payload)))
        return code, out.getvalue(), err.getvalue()

    def test_an_interactive_foreman_is_queued_and_told_nothing_wakes_it(self):
        # No watcher runs and none fired for a live CLI: the session is
        # closed, idle past its watcher, or not restarted since the live
        # reader's hooks were added to the settings.
        # Nothing reads the message until a reader runs, or until a drainer
        # does once the session is headless; the sender is told so, not
        # that it was delivered.
        state = self.live()

        code, _, err = self.tell("Hopper", "hi")

        self.assertEqual(code, 4)
        # Nothing promises a reader: the session may not have loaded the
        # hooks.
        self.assertIn("no reader of its live session runs", err)
        self.assertIn("not restarted since the live reader's hooks", err)
        self.assertNotIn("is read at", err)
        # The settings hold the hooks, so tell calls them no proposal. Until
        # every interactive coordinator session has restarted
        # (docs/plan/notes/live-reader-hooks-2026-12-01.md), a message that
        # cannot wait goes by SendMessage to the live session
        # (docs/rules/process/escalate-to-main.md).
        self.assertNotIn("hooks are applied", err)
        self.assertIn("has restarted", err)
        self.assertIn("SendMessage", err)
        self.assertIn("live-reader-hooks-2026-12-01.md", err)
        call, = self.calls()
        self.assertEqual(call, '["%s", "--", "hi"]' % state)

    def test_an_interactive_foreman_with_a_watcher_is_woken(self):
        state = self.live()
        self.hold_watch(state)

        code, out, err = self.tell("Hopper", "hi")

        self.assertEqual((code, err), (0, ""))
        self.assertIn("woken", out)
        self.assertEqual(len(self.calls()), 1)

    def test_an_interactive_foreman_whose_watcher_fired_reads_at_turn_end(
            self):
        state = self.live()
        with open(state + ".watch.fired", "w", encoding="utf-8") as f:
            json.dump({"cli": tell.process_identity(os.getpid())}, f)

        code, out, err = self.tell("Hopper", "hi")

        self.assertEqual((code, err), (0, ""))
        self.assertIn("when its current turn ends", out)

    def test_a_watcher_that_fired_for_a_dead_cli_wakes_nothing(self):
        state = self.live()
        with open(state + ".watch.fired", "w", encoding="utf-8") as f:
            json.dump({"cli": [self.dead_pid(), 1]}, f)

        self.assertEqual(self.tell("Hopper", "hi")[0], 4)

    def test_a_failed_send_to_an_interactive_foreman_fails_the_tell(self):
        self.hold_watch(self.live())
        with open(self.script, "w", encoding="utf-8") as f:
            f.write("import sys\nsys.exit(1)\n")

        self.assertEqual(self.tell("Hopper", "hi")[0], 1)

    def test_a_watcher_that_starts_during_the_probe_still_runs(self):
        # The sender looks for a watcher after its send (tell.reach). A
        # watcher that starts while it looks must run and wake the session:
        # a probe that took the watcher's lock would make it leave at once,
        # and nothing would wake the session (formal/foreman_inbox_live.tla,
        # known bug probeLock). The probe's own lock call on STATE.watch
        # starts the watcher.
        state = self.live()
        self.queue(state, "first")
        looked, started = [], []
        real = tell.fcntl

        def during(fd):
            # Once: the watcher's own lock call comes through here too.
            if not looked and os.readlink(
                    "/proc/self/fd/%d" % fd).endswith(".watch"):
                looked.append(fd)
                started.append(self.hook("watch"))

        class Probed:
            def __getattr__(self, name):
                return getattr(real, name)

            def flock(self, fd, operation):
                result = real.flock(fd, operation)
                during(fd)
                return result

            def fcntl(self, fd, command, arg=0):
                result = real.fcntl(fd, command, arg)
                during(fd)
                return result

        tell.fcntl = Probed()
        self.addCleanup(setattr, tell, "fcntl", real)

        code, out, err = self.tell("Hopper", "hi")

        self.assertEqual(started[0][0], 2, "the watcher left at once")
        self.assertEqual((code, err), (0, ""))
        self.assertIn("when its current turn ends", out)

    def queue(self, state, *texts):
        paths = inbox.Paths(state)
        return [inbox.link(paths, text.encode()) for text in texts]

    def test_the_prompt_hook_gives_the_queued_messages_and_keeps_them(self):
        state = self.live()
        names = self.queue(state, "first", "second")

        code, out, err = self.hook("prompt")

        self.assertEqual((code, err), (0, ""))
        context = json.loads(out)["hookSpecificOutput"]
        self.assertEqual(context["hookEventName"], "UserPromptSubmit")
        text = context["additionalContext"]
        self.assertLess(text.index("message 1:\nfirst"),
                        text.index("message 2:\nsecond"))
        self.assertNotIn(inbox.MAY_REPEAT, text)
        # Given, not yet read: queued and marked until the next hook of
        # this CLI.
        self.assertEqual(sorted(os.listdir(state + ".inbox")), names)
        with open(state + ".mark", encoding="utf-8") as f:
            self.assertEqual(f.read().split(), names)

    def test_the_next_hook_of_the_same_cli_deletes_what_was_given(self):
        state = self.live()
        self.queue(state, "first")
        self.hook("prompt")

        code, out, _ = self.hook("stop", stop_hook_active=False)

        self.assertEqual((code, out), (0, ""))
        self.assertEqual(os.listdir(state + ".inbox"), [])
        self.assertFalse(os.path.exists(state + ".mark"))

    def test_the_stop_hook_blocks_with_what_came_during_the_turn(self):
        state = self.live()
        self.queue(state, "first")
        self.hook("prompt")
        self.queue(state, "second")

        code, out, _ = self.hook("stop", stop_hook_active=False)

        self.assertEqual(code, 0)
        decision = json.loads(out)
        self.assertEqual(decision["decision"], "block")
        self.assertIn("message 2:\nsecond", decision["reason"])
        self.assertNotIn("first", decision["reason"])
        self.assertEqual(len(os.listdir(state + ".inbox")), 1)

    def test_a_stop_hook_already_continuing_only_confirms(self):
        # stop_hook_active: the CLI continues for a Stop hook already; a
        # second block in a row would count toward the CLI's cap. What came
        # meanwhile waits for the watcher's wake.
        state = self.live()
        self.queue(state, "first")
        self.hook("stop", stop_hook_active=False)
        self.queue(state, "second")

        code, out, _ = self.hook("stop", stop_hook_active=True)

        self.assertEqual((code, out), (0, ""))
        self.assertEqual(len(os.listdir(state + ".inbox")), 1)
        self.assertFalse(os.path.exists(state + ".mark"))

    def test_a_new_cli_gets_what_an_ended_one_was_given_as_a_repeat(self):
        state = self.live()
        self.queue(state, "first")
        # The CLI the batch was given to is another process than the one
        # whose hook runs next: it ended, and a new one began.
        self.hook("prompt", cli=self.cli())

        code, out, _ = self.hook("prompt")

        text = json.loads(out)["hookSpecificOutput"]["additionalContext"]
        self.assertIn("message 1 " + inbox.MAY_REPEAT + ":\nfirst", text)
        self.assertEqual(len(os.listdir(state + ".inbox")), 1)

    def test_a_hook_reads_nothing_while_a_drainer_holds_the_lock(self):
        state = self.live()
        self.queue(state, "first")
        self.hold(state + ".lock")

        self.assertEqual(self.hook("prompt"), (0, "", ""))
        self.assertFalse(os.path.exists(state + ".mark"))

    # Every Claude Code session of the repository runs the hooks, russ's own
    # included (Main, 2026-12-01: "the watcher exits at once in any session
    # that is not a named coordinator in the efforts table, so russ's own
    # sessions are untouched"). A session is named by the hook input's
    # session_id (hooks reference, "Common input fields"); one that names
    # none, or none that the session file of a coordinator of the table
    # marked interactive holds, is no coordinator, and the hook ends at once
    # having made no file and printed nothing.

    def strangers(self):
        """Session files no hook may touch, each holding a message, and the
        hook inputs of sessions that are no named coordinator."""
        files = [
            # Lamport (foreman-11) and Milner (foreman-12), interactive,
            # naming no session and an empty one: a session with no
            # identity must not match them.
            self.live(number=11, session=ABSENT),
            self.live(number=12, session=""),
            # Interactive and naming S1, but no coordinator of the table.
            self.live(number=99, session="S1"),
            # Hopper names S1 but is headless: its drainer reads.
            self.live(number=5, session="S1", mode="headless"),
        ]
        for path in files:
            self.queue(path, "for " + os.path.basename(path))
        inputs = [
            ("no session_id", {"session": ABSENT}),
            ("an empty session_id", {"session": ""}),
            ("a session_id that is no string", {"session": 11}),
            ("S1, no named interactive coordinator", {"session": "S1"}),
            ("an unknown session", {"session": "S9"}),
            ("input that is no JSON", {"stdin": io.StringIO("not json")}),
            ("input that is no object", {"stdin": io.StringIO("[1]")}),
        ]
        return files, inputs

    def tree(self):
        """Every file under the state directory, with its contents."""
        found = {}
        for top, _, names in os.walk(self.state):
            for name in names:
                with open(os.path.join(top, name), "rb") as f:
                    found[os.path.join(top, name)] = f.read()
        return found

    def assert_ends_at_once_for_strangers(self, event):
        _, inputs = self.strangers()
        before = self.tree()
        for label, given in inputs:
            with self.subTest(input=label):
                # A watcher that took the session as its own would hold
                # STATE.watch and wake for the queued message (2), or wait
                # its hour; its deadline is no exit here.
                self.assertEqual(
                    self.hook(event, seconds=3600, stop_hook_active=False,
                              reason="clear", **given),
                    (0, "", ""))
                self.assertEqual(self.tree(), before)

    def test_the_prompt_hook_ends_at_once_in_a_session_no_coordinator(self):
        self.assert_ends_at_once_for_strangers("prompt")

    def test_the_stop_hook_ends_at_once_in_a_session_no_coordinator(self):
        self.assert_ends_at_once_for_strangers("stop")

    def test_the_watcher_ends_at_once_in_a_session_no_coordinator(self):
        self.assert_ends_at_once_for_strangers("watch")

    def test_the_end_hook_ends_at_once_in_a_session_no_coordinator(self):
        self.assert_ends_at_once_for_strangers("end")

    def test_a_hook_reads_nothing_when_the_efforts_table_is_unreadable(self):
        # Fails closed: no table, no named coordinator.
        state = self.live()
        self.queue(state, "first")
        os.unlink(self.efforts)

        for event in ("prompt", "stop", "watch", "end"):
            with self.subTest(event=event):
                self.assertEqual(self.hook(event, stop_hook_active=False),
                                 (0, "", ""))
        self.assertEqual(sorted(os.listdir(self.state)),
                         ["foreman-5.session.json",
                          "foreman-5.session.json.inbox",
                          "foreman-5.session.json.seq",
                          "foreman-5.session.json.seq.lock"])

    def test_a_hook_with_no_state_directory_or_bad_input_does_nothing(self):
        self.assertEqual(self.hook("prompt"), (0, "", ""))
        self.live()
        self.assertEqual(
            self.hook("prompt", stdin=io.StringIO("not json")), (0, "", ""))

    # A hook's exit status is read by the CLI: 2 blocks a prompt or a Stop
    # (hooks reference, "Exit code 2 behavior"), so every path but the
    # watcher's wake exits 0 and names its error on stderr
    # (docs/rules/style/host-tooling-has-style.md).

    def test_a_hook_with_bad_arguments_exits_0(self):
        for argv in (["--hook", "bogus"],
                     ["--hook", "prompt", "--cli-pid", "x"],
                     ["--hook", "watch", "--watch-seconds", "x"]):
            with self.subTest(argv=argv):
                err = io.StringIO()
                code = tell.main(argv, io.StringIO(), err,
                                 stdin=io.StringIO('{"session_id": "S1"}'))
                self.assertEqual(code, 0)
                self.assertIn("tell.py --hook", err.getvalue())

    def test_a_hook_that_fails_unexpectedly_exits_0(self):
        # A hook record that is no list of names: given() raises TypeError.
        state = self.live()
        self.queue(state, "first")
        with open(state + ".hook", "w", encoding="utf-8") as f:
            json.dump({"names": 5,
                       "cli": tell.process_identity(os.getpid())}, f)

        for event in ("prompt", "stop"):
            with self.subTest(event=event):
                code, out, err = self.hook(event, stop_hook_active=False)
                self.assertEqual((code, out), (0, ""))
                self.assertIn("TypeError", err)

    def test_the_watcher_wakes_the_cli_for_a_message_no_batch_holds(self):
        state = self.live()
        self.queue(state, "first")

        code, out, err = self.hook("watch")

        self.assertEqual((code, out), (2, ""))
        self.assertIn("1 message", err)
        self.assertNotIn("first", err)
        with open(state + ".watch.fired", encoding="utf-8") as f:
            self.assertEqual(json.load(f)["cli"],
                             tell.process_identity(os.getpid()))

    def test_the_watcher_does_not_wake_for_what_was_given(self):
        state = self.live()
        self.queue(state, "first")
        self.hook("prompt")

        self.assertEqual(self.hook("watch"), (0, "", ""))

    def test_a_second_watcher_leaves_at_once(self):
        state = self.live()
        self.queue(state, "first")
        self.hold_watch(state)

        self.assertEqual(self.hook("watch"), (0, "", ""))
        self.assertFalse(os.path.exists(state + ".watch.fired"))

    def test_a_watcher_clears_the_last_wake_when_it_starts(self):
        # A fired file names a wake that its turn's Stop hook served; once a
        # new watcher runs, tell must not answer from the old wake.
        state = self.live()
        with open(state + ".watch.fired", "w", encoding="utf-8") as f:
            json.dump({"cli": tell.process_identity(os.getpid())}, f)

        self.assertEqual(self.hook("watch"), (0, "", ""))
        self.assertFalse(os.path.exists(state + ".watch.fired"))

    def watcher(self, cli, seconds=3600):
        """Starts a watcher hook in a thread; returns the thread, the list
        its exit status is appended to, and a descriptor that reads end of
        file once the thread's call has returned or raised."""
        results = []
        done, ended = os.pipe()
        self.addCleanup(os.close, done)

        def watch():
            try:
                results.append(tell.main(
                    ["--hook", "watch", "--state-dir", self.state,
                     "--efforts", self.efforts, "--cli-pid", str(cli),
                     "--watch-seconds", str(seconds)],
                    io.StringIO(), io.StringIO(),
                    stdin=io.StringIO('{"session_id": "S1"}')))
            finally:
                os.close(ended)

        thread = threading.Thread(target=watch)
        thread.start()
        self.addCleanup(thread.join)
        return thread, results, done

    def test_the_watcher_wakes_for_a_message_linked_while_it_waits(self):
        state = self.live()
        with open(state + ".watch.fired", "w", encoding="utf-8") as f:
            f.write("{}")
        # The watcher removes the last wake's file after its first listing,
        # once its inotify watch is in place: the IN_DELETE of that file is
        # the signal that a link from now on reaches it only through the
        # watch (man 7 inotify).
        events = inbox.LIBC.inotify_init1(os.O_CLOEXEC)
        self.assertGreaterEqual(events, 0)
        self.addCleanup(os.close, events)
        self.assertGreaterEqual(inbox.LIBC.inotify_add_watch(
            events, os.fsencode(self.state), IN_DELETE), 0)
        # A bound, not a delay: a watcher that misses the link ends at its
        # deadline with 0, and the test fails instead of hanging.
        thread, results, done = self.watcher(os.getpid(), seconds=30)

        ready = select.select([events, done], [], [])[0]
        self.assertEqual(ready, [events], "the watcher ended before waiting")
        os.read(events, inbox.INOTIFY_READ_SIZE)
        self.queue(state, "first")
        thread.join()

        self.assertEqual(results, [2])

    def waiting_watcher(self, state, cli):
        """Starts a watcher of `cli` and returns, as watcher() does, once it
        waits: it removes the last wake's file after its first look, with
        its inotify watches in place (man 7 inotify), so an IN_DELETE of
        that file says that it waits."""
        with open(state + ".watch.fired", "w", encoding="utf-8") as f:
            f.write("{}")
        events = inbox.LIBC.inotify_init1(os.O_CLOEXEC)
        self.assertGreaterEqual(events, 0)
        self.addCleanup(os.close, events)
        self.assertGreaterEqual(inbox.LIBC.inotify_add_watch(
            events, os.fsencode(self.state), IN_DELETE), 0)
        started = self.watcher(cli)
        ready = select.select([events, started[2]], [], [])[0]
        self.assertEqual(ready, [events], "the watcher ended before waiting")
        return started

    def assert_ends_soon(self, state, thread, done, bound=60):
        """The watcher's thread ends within `bound` seconds (not a delay: it
        is met at once or the test fails); a watcher still waiting is woken
        by a message, so that the test ends."""
        if not select.select([done], [], [], bound)[0]:
            self.queue(state, "end the watcher")
            thread.join()
            self.fail("the watcher outlived its session")
        thread.join()

    def test_the_watcher_ends_when_its_session_ends(self):
        # SessionEnd runs at /clear, at /resume of another session and at
        # exit (hooks reference, "SessionEnd"); after /clear or /resume the
        # CLI process lives on, so its pidfd does not end the watcher, and
        # the hooks reference says nothing of killing a background hook of
        # an interactive session. The end hook does.
        state = self.live()
        thread, results, done = self.waiting_watcher(state, os.getpid())

        self.assertEqual(self.hook("end", reason="clear"), (0, "", ""))

        self.assert_ends_soon(state, thread, done)
        self.assertEqual(results, [0])

    def test_the_end_of_another_cli_s_session_leaves_the_watcher(self):
        state = self.live()
        thread, results, done = self.waiting_watcher(state, os.getpid())

        self.assertEqual(self.hook("end", cli=self.cli(), reason="other"),
                         (0, "", ""))
        self.queue(state, "first")

        self.assert_ends_soon(state, thread, done)
        self.assertEqual(results, [2])

    def test_a_watcher_of_a_later_session_of_the_cli_is_not_ended(self):
        # /resume back into the coordinator's session: the same CLI process
        # starts a watcher after the end hook of its earlier session ran.
        state = self.live()
        self.hook("end", reason="resume")
        self.queue(state, "first")

        self.assertEqual(self.hook("watch")[0], 2)

    def test_the_watcher_ends_with_its_cli(self):
        self.live()
        child = subprocess.Popen([sys.executable, "-c",
                                  "import sys; sys.stdin.read()"],
                                 stdin=subprocess.PIPE)
        thread, results, _ = self.watcher(child.pid)

        child.stdin.close()
        child.wait()
        thread.join()

        self.assertEqual(results, [0])

    def test_the_settings_hooks_are_the_proposed_hooks_and_the_guards(self):
        # .claude/settings.json holds the live reader's hooks as hooks.json
        # gives them, beside the PreToolUse guards it holds of its own,
        # pinned here entry for entry: a guard whose command, timeout or
        # onFailure changed would pass an equality that read the guards back
        # from the settings file itself.
        root = os.path.dirname(os.path.dirname(os.path.dirname(
            os.path.abspath(tell.__file__))))
        with open(os.path.join(root, LIVE_HOOKS), encoding="utf-8") as f:
            live = json.load(f)["hooks"]
        with open(os.path.join(root, SETTINGS), encoding="utf-8") as f:
            settings = json.load(f)["hooks"]
        guards = [
            {"matcher": "Bash|Monitor",
             "hooks": [{"type": "command",
                        "command": "python3 -I "
                                   "\"${CLAUDE_PROJECT_DIR%%/lanes/*}\""
                                   "/tools/agents/bash_guard.py",
                        "timeout": 10, "onFailure": "block"}]},
            {"matcher": "Agent",
             "hooks": [{"type": "command",
                        "command": "python3 -I "
                                   "\"${CLAUDE_PROJECT_DIR%%/lanes/*}\""
                                   "/tools/agents/agent_guard.py",
                        "timeout": 10, "onFailure": "block"}]},
        ]
        self.assertEqual(settings, {**live, "PreToolUse": guards})
        self.assertEqual([g["matcher"] for g in settings["PreToolUse"]],
                         ["Bash|Monitor", "Agent"])

    def test_the_proposed_hooks_run_the_readers_and_the_watcher(self):
        # The hooks reference (https://code.claude.com/docs/en/hooks):
        # UserPromptSubmit's additionalContext and Stop's block reach the
        # model; asyncRewake "wakes Claude on exit code 2", and the CLI
        # still enforces the hook's timeout, so the watcher leaves before
        # it; SessionEnd ends it. The test above holds the real settings to
        # these hooks. Every command fails open before Python starts (the
        # next test): the path is computed and left when no file is there,
        # and the readers turn any non-zero exit into 0, so only watch's
        # exit 2, the wake, passes through.
        root = os.path.dirname(os.path.dirname(os.path.dirname(
            os.path.abspath(tell.__file__))))
        with open(os.path.join(root, LIVE_HOOKS), encoding="utf-8") as f:
            hooks = json.load(f)["hooks"]
        path = ('t="${CLAUDE_PROJECT_DIR%%/lanes/*}"'
                "/tools/agents/tell.py; [ -f \"$t\" ] || exit 0; ")
        wake = (path + 'python3 -I "$t" --hook watch; '
                "[ $? -eq 2 ] && exit 2; exit 0")
        reader = path + 'python3 -I "$t" --hook '
        self.assertEqual(sorted(hooks), ["SessionEnd", "SessionStart",
                                         "Stop", "UserPromptSubmit"])
        for event, name in (("UserPromptSubmit", "prompt"),
                            ("Stop", "stop"), ("SessionStart", None)):
            with self.subTest(event=event):
                ours = {h["command"]: h for g in hooks[event]
                        for h in g["hooks"]}
                watch = ours.pop(wake)
                self.assertIs(watch["asyncRewake"], True)
                self.assertEqual(watch["timeout"], tell.WATCH_TIMEOUT)
                self.assertEqual(list(ours),
                                 [reader + name + " || exit 0"] if name
                                 else [])
                for hook in ours.values():
                    self.assertNotIn("asyncRewake", hook)
        end, = [h for g in hooks["SessionEnd"] for h in g["hooks"]]
        self.assertEqual(end["command"], reader + "end || exit 0")
        self.assertNotIn("asyncRewake", end)
        self.assertLess(tell.WATCH_SECONDS, tell.WATCH_TIMEOUT)

    def test_the_tell_commands_fail_open_before_python_starts(self):
        # When the computed script path names no file -- CLAUDE_PROJECT_DIR
        # unset, or a tree without tools/agents/tell.py -- python3 itself
        # exits 2 ("can't open file") before tell.py's catch-all in hook()
        # runs, and exit 2 blocks a UserPromptSubmit prompt and a Stop
        # (hooks reference). Each command of hooks.json runs here under sh,
        # as tools/agents/bash_guard_test.py:test_the_hooks_run_the_main_checkouts_guards
        # runs its shell-expansion test. Each tree sits under TEST_TMPDIR
        # and its path must hold no /lanes/, from which the command would
        # strip it to the main checkout's tell.py. The stubs that exit 2 and
        # 1 show a reader turning every non-zero exit into 0 and watch
        # passing tell.py's 2 alone.
        root = os.path.dirname(os.path.dirname(os.path.dirname(
            os.path.abspath(tell.__file__))))
        with open(os.path.join(root, LIVE_HOOKS), encoding="utf-8") as f:
            hooks = json.load(f)["hooks"]
        commands = [h["command"] for groups in hooks.values()
                    for g in groups for h in g["hooks"]]
        cases = [(None, None)]
        for status in (None, 2, 1):
            tree = tempfile.TemporaryDirectory(
                dir=os.environ["TEST_TMPDIR"])
            self.addCleanup(tree.cleanup)
            agents = os.path.join(tree.name, "tree", "tools", "agents")
            os.makedirs(agents)
            project = os.path.dirname(os.path.dirname(agents))
            self.assertNotIn("/lanes/", project, project)
            if status is not None:
                with open(os.path.join(agents, "tell.py"), "w",
                          encoding="utf-8") as f:
                    f.write("import sys\nsys.exit(%d)\n" % status)
            cases.append((project, status))
        for command in sorted(set(commands)):
            for project, status in cases:
                with self.subTest(command=command[-30:], project=project):
                    env = {"PATH": os.environ.get("PATH", "")}
                    if project is not None:
                        env["CLAUDE_PROJECT_DIR"] = project
                    done = subprocess.run(["sh", "-c", command],
                                          capture_output=True, text=True,
                                          check=False, env=env)
                    self.assertEqual(
                        (done.returncode, done.stdout),
                        (2 if status == 2 and "--hook watch" in command
                         else 0, ""),
                        (command, project, done.stderr))

    def test_the_commands_leave_a_shell_that_cli_process_walks_past(self):
        # The watch command keeps its shell to map the status, so Python's
        # parent is that shell and not the CLI: cli_process() must walk past
        # it to the process the watcher's pidfd waits on. This process
        # stands for the CLI, and a stub tell.py prints what the walk finds.
        root = os.path.dirname(os.path.dirname(os.path.dirname(
            os.path.abspath(tell.__file__))))
        with open(os.path.join(root, LIVE_HOOKS), encoding="utf-8") as f:
            hooks = json.load(f)["hooks"]
        tree = tempfile.TemporaryDirectory(dir=os.environ["TEST_TMPDIR"])
        self.addCleanup(tree.cleanup)
        agents = os.path.join(tree.name, "tools", "agents")
        os.makedirs(agents)
        with open(os.path.join(agents, "tell.py"), "w",
                  encoding="utf-8") as f:
            f.write("import sys\nsys.path.insert(0, %r)\n"
                    "import tell\nprint(tell.cli_process())\n"
                    % os.path.dirname(os.path.abspath(tell.__file__)))
        for command in sorted({h["command"] for groups in hooks.values()
                               for g in groups for h in g["hooks"]}):
            with self.subTest(command=command[-30:]):
                done = subprocess.run(
                    ["sh", "-c", command], capture_output=True, text=True,
                    check=False, env={"PATH": os.environ.get("PATH", ""),
                                      "CLAUDE_PROJECT_DIR": tree.name})
                self.assertEqual((done.returncode, done.stdout),
                                 (0, "%d\n" % os.getpid()), done.stderr)

    def test_the_watcher_leaves_at_its_deadline_while_it_waits(self):
        # A deadline that passes while the watcher waits, with no event: it
        # leaves, as it must before the CLI's hook timeout.
        state = self.live()
        thread, results, done = self.watcher(os.getpid(), seconds=0.5)

        self.assert_ends_soon(state, thread, done, bound=20)
        self.assertEqual(results, [0])

    def test_the_watcher_ends_quietly_at_its_deadline(self):
        state = self.live()
        self.assertEqual(self.hook("watch"), (0, "", ""))
        self.queue(state, "first")
        self.assertEqual(self.hook("watch")[0], 2)

    # F972 (Main 516, 531, 657): "Main" is no foreman and has no session
    # file; the message is queued in Main's inbox and tell returns, and a
    # drainer, started if none holds the lock, sends it through
    # wake_orchestrator.py's switch route. A foreman's own turn has
    # DCFS_DISPATCHER set to the foreman's session, so the drainer starts
    # without the foreman's variables.
    FOREMAN = {"DCFS_DISPATCHER": "claude abc opus", "KEEP": "1",
               "DCFS_DISPATCHER_STATE": "/x/foreman-20.session.json"}

    def test_main_goes_to_the_switch_route_with_the_senders_name(self):
        code, out, err = self.tell_main(self.FOREMAN, "Main", "ready")

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.queued(),
                         ["Erlang (foreman-20) to Main: ready"])
        (argv, environ), = self.wake_calls()
        self.assertEqual(argv[0], "--drain-fd")
        self.assertEqual(argv[2:], ["--log", os.path.join(
            self.state, os.path.basename(wake_orchestrator.DEFAULT_LOG))])
        self.assertEqual(environ, ["KEEP"])

    def test_main_returns_queued_while_the_drainers_send_never_ends(self):
        # Main 657, 658: tell waits on nothing, so it needs no bound. The
        # drainer blocks until the test releases it, after tell returned.
        code, _, err = self.tell_main({}, "Main", "hi")

        self.assertEqual((code, err), (0, ""))
        self.assertEqual(self.queued(), ["unknown to Main: hi"])
        (child, kwargs), = self.drainers
        self.assertIsNone(child.poll())
        self.assertTrue(kwargs["start_new_session"])
        self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
        # The drainer's output goes to main.drain.log beside main.inbox/, as
        # a foreman drainer's goes to STATE.drain.log
        # (foreman_session.start_drainer): a usage error or a crash in the
        # drainer leaves a trace.
        drain_log = os.path.join(self.state, "main.drain.log")
        self.assertEqual(self.streams, [
            {"stdout": drain_log, "stderr": drain_log}])
        self.assertNotIn("timeout", kwargs)

    def test_main_is_matched_in_any_case(self):
        self.assertEqual(self.tell_main({}, " mAIN", "hi")[0], 0)
        self.assertEqual(len(self.wake_calls()), 1)

    def test_a_sender_the_roster_does_not_name_is_unknown(self):
        for environ in ({}, {"DCFS_DISPATCHER_STATE":
                                "/x/foreman-99.session.json"},
                        {"DCFS_DISPATCHER_STATE": "/x/other.json"}):
            self.assertEqual(self.tell_main(environ, "Main", "hi")[0], 0)
        self.assertEqual(self.queued(), ["unknown to Main: hi"] * 3)
        # The first drainer still holds the lock: the others start none.
        self.assertEqual(len(self.wake_calls()), 1)

    def test_a_message_that_cannot_be_queued_fails_the_tell(self):
        with open(self.state, "w", encoding="utf-8"):
            pass

        code, _, err = self.tell_main({}, "Main", "hi")

        self.assertEqual(code, 1)
        self.assertIn("turn text", err)
        self.assertEqual(self.drainers, [])

    def test_a_drainer_that_cannot_start_leaves_the_message_queued(self):
        def fails(argv, **kwargs):
            raise OSError("no python")

        code, _, err = self.tell_main({}, "Main", "hi", popen=fails)

        self.assertEqual(code, 0)
        self.assertIn("no drainer started", err)
        self.assertEqual(self.queued(), ["unknown to Main: hi"])

    def test_main_without_a_message_is_a_sweep(self):
        # Nothing waits: no drainer.
        self.assertEqual(self.tell_main({}, "Main")[0], 0)
        self.assertEqual(self.drainers, [])

        def fails(argv, **kwargs):
            raise OSError("no python")

        self.tell_main({}, "Main", "hi", popen=fails)
        # A message waits and no drainer holds the lock: the sweep starts
        # one, and queues nothing.
        self.assertEqual(self.tell_main({}, "Main")[0], 0)
        self.assertEqual(len(self.drainers), 1)
        self.assertEqual(self.queued(), ["unknown to Main: hi"])

    def test_a_foreman_still_needs_a_message(self):
        code, _, err = self.tell("Hopper")

        self.assertEqual(code, 2)
        self.assertEqual(self.calls(), [])

    def test_mains_inbox_is_beside_the_wake_log(self):
        self.assertEqual(os.path.expanduser(tell.DEFAULT_STATE_DIR),
                         os.path.dirname(os.path.expanduser(
                             wake_orchestrator.DEFAULT_LOG)))

    def test_the_sender_may_be_named_for_a_caller_that_is_no_foreman(self):
        self.assertEqual(
            self.tell_main({}, "--from", "deferred sweep", "Main", "idle")[0],
            0)
        self.assertEqual(self.queued(), ["deferred sweep to Main: idle"])

    def test_main_needs_no_roster(self):
        os.unlink(self.efforts)
        self.assertEqual(self.tell_main({}, "Main", "hi")[0], 0)
        self.assertEqual(self.queued(), ["unknown to Main: hi"])

    def test_an_unreadable_table_is_no_answer(self):
        os.unlink(self.efforts)

        code, out, err = self.tell("Hopper", "hi")

        self.assertEqual(code, 2)
        self.assertEqual(self.calls(), [])


if __name__ == "__main__":
    unittest.main()
