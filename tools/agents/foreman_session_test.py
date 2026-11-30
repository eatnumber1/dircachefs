# SPDX-License-Identifier: MIT
"""Tests of the inbox of foreman_session.py (formal/README-foreman-inbox.md),
with real processes: every send is a foreman_session.py process, the drainer
is the one it starts and the coordinator is a fake CLI (session_fixture).
Nothing sleeps: a test waits on fifos, locks and processes, and a timeout is
only a hang guard."""

import contextlib
import datetime
import errno
import fcntl
import io
import json
import os
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import unittest.mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import foreman
import foreman_session
import inbox
import liveness_scan
import outage_fixture
import session_fixture as fixture
import wake_orchestrator

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "testdata")
MAY_REPEAT = ("may repeat one you already read; if you acted on it, do not "
              "act again")


ADMISSION_STUB = """\
import json, os, sys
verdict = %r
with open(%r, "a", encoding="utf-8") as f:
    f.write(json.dumps(sys.argv[1:]) + "\\n")
if sys.argv[1] == "reservation-complete":
    sys.exit(0)
model = sys.argv[sys.argv.index("--model") + 1]
word = open(verdict, encoding="utf-8").read() if os.path.exists(verdict) else ""
if word.startswith("refuse"):
    print("admission: Claude week budget is 0.40 points an hour, the burn "
          "1.93 does not fit", file=sys.stderr)
    sys.exit(1)
if word.startswith("silent"):
    sys.exit(0)
print("admitted: " + model)
"""


class LoginEnvironmentTest(unittest.TestCase):
    """A coordinator's turns, and the runs they start, use the Claude login
    its session file names (russ, 2026-12-01, of spending from his second
    account: "Yes, proceed as planned."), whoever's send started its
    drainer."""

    def files(self, **state):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        files = foreman_session.Files(os.path.join(tmp.name, "s.json"))
        with open(files.state, "w", encoding="utf-8") as f:
            json.dump(dict(state, lane="/lane", backend="claude"), f)
        return files

    def test_a_session_that_names_a_login_runs_under_it(self):
        files = self.files(config_dir="~/.claude-2")

        env = foreman_session.login_environment(
            files, {"HOME": "/home/u", "PATH": "/bin"})

        self.assertEqual(env, {"HOME": "/home/u", "PATH": "/bin",
                               "CLAUDE_CONFIG_DIR": "/home/u/.claude-2"})

    def test_a_session_that_names_none_drops_its_senders_login(self):
        files = self.files()

        env = foreman_session.login_environment(
            files, {"HOME": "/home/u",
                    "CLAUDE_CONFIG_DIR": "/home/u/.claude-2"})

        self.assertEqual(env, {"HOME": "/home/u"})

    def test_a_named_login_replaces_its_senders(self):
        files = self.files(config_dir="/home/u/.claude-2")

        env = foreman_session.login_environment(
            files, {"HOME": "/home/u", "CLAUDE_CONFIG_DIR": "/elsewhere"})

        self.assertEqual(env["CLAUDE_CONFIG_DIR"], "/home/u/.claude-2")


class SpendNoteTest(unittest.TestCase):
    """A coordinator sees what its own turns cost (russ, 2026-11-29, of
    the quota redesign's visibility change: "I approve it")."""

    NOW = datetime.datetime(2026, 12, 1, 12, 0, tzinfo=datetime.timezone.utc)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.files = foreman_session.Files(os.path.join(tmp.name, "s.json"))
        os.makedirs(self.files.inbox, exist_ok=True)

    def result(self, *costs):
        return {"type": "result", "model_usage_since_last_result": {
            "model-%d" % i: {"costUSD": cost}
            for i, cost in enumerate(costs)}}

    def test_a_result_adds_its_turns_cost_as_one_line(self):
        foreman_session.record_spend(
            self.files, self.result(0.25, 0.5), self.NOW)

        with open(self.files.spend, encoding="utf-8") as f:
            (line,) = f.read().splitlines()
        self.assertEqual(json.loads(line),
                         {"at": "2026-12-01T12:00:00+00:00", "usd": 0.75})

    def test_an_event_with_no_cost_adds_nothing(self):
        for event in ({"type": "assistant"}, {"type": "result"},
                      {"type": "result",
                       "model_usage_since_last_result": "x"}):
            foreman_session.record_spend(self.files, event, self.NOW)

        self.assertFalse(os.path.exists(self.files.spend))

    def test_the_note_sums_the_last_seven_days(self):
        old = self.NOW - datetime.timedelta(days=8)
        foreman_session.record_spend(self.files, self.result(100.0), old)
        for hours in (30, 2):
            foreman_session.record_spend(
                self.files, self.result(1.5),
                self.NOW - datetime.timedelta(hours=hours))

        note = foreman_session.spend_note(self.files, self.NOW)

        self.assertIn("$3.00 at list prices over the last 7 days", note)
        self.assertIn("2 turns, $1.50 a turn", note)

    def test_no_spend_is_no_note(self):
        self.assertIsNone(foreman_session.spend_note(self.files, self.NOW))
        with open(self.files.spend, "w", encoding="utf-8") as f:
            f.write("not json\n")
        self.assertIsNone(foreman_session.spend_note(self.files, self.NOW))

    def test_a_turns_prompt_opens_with_the_note(self):
        with open(os.path.join(self.files.inbox, "00000000000000000001"),
                  "w", encoding="utf-8") as f:
            f.write("hello")
        plain = foreman_session.prompt_of(
            self.files, ["00000000000000000001"], [], set())
        foreman_session.record_spend(
            self.files, self.result(2.0),
            datetime.datetime.now(datetime.timezone.utc))

        noted = foreman_session.prompt_of(
            self.files, ["00000000000000000001"], [], set())

        self.assertEqual(plain, "message 1:\nhello")
        self.assertTrue(noted.startswith("quota note: your turns cost $2.00"))
        self.assertTrue(noted.endswith("\n\n" + plain))


class InboxTest(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = temp.name
        self.lane = os.path.join(self.root, "lane")
        os.makedirs(self.lane)
        # No test here runs a real scan (/proc, Main's checkout, the ledger
        # flock) unless it patches after_event itself.
        patcher = unittest.mock.patch.object(
            liveness_scan, "after_event", lambda cache_dir, environ: None)
        patcher.start()
        self.addCleanup(patcher.stop)
        # Admission is a stub that admits unless the verdict file says
        # otherwise, and logs the arguments it was asked with.
        self.verdict = os.path.join(self.root, "verdict")
        self.asked_path = os.path.join(self.root, "asked.jsonl")
        stub = os.path.join(self.root, "admit_stub.py")
        with open(stub, "w", encoding="utf-8") as f:
            f.write(ADMISSION_STUB % (self.verdict, self.asked_path))
        self.environ = {"PATH": os.environ["PATH"], "HOME": self.root,
                        "DCFS_ADMISSION_CMD": f"{sys.executable} -I {stub}"}
        # In a lane or gate checkout main_script names main's real file, and
        # a drain() would execv into it, replacing the test process (the
        # test then "passes" with exit 0). So the code under test is a file
        # that is its own main, unless a test patches SCRIPT itself.
        script = os.path.join(self.root, "foreman_session.py")
        for name, value in (
                ("SCRIPT", script),
                ("CODE", liveness_scan.code_identity(script))):
            patcher = unittest.mock.patch.object(
                foreman_session, name, value, create=True)
            patcher.start()
            self.addCleanup(patcher.stop)

    def coordinator(self, kind="claude", session=True):
        """A saved coordinator of `kind` and its fake CLI: (state, fake)."""
        fake = fixture.make_fake(
            os.path.join(self.root, "bin", "fake_" + kind), kind)
        self.addCleanup(fixture.unblock, fake)
        state = os.path.join(self.root, kind + ".json")
        fixture.save_state(state, self.lane, kind, session=session)
        return state, fake

    def test_configure_resolves_padded_models_as_unpadded_models(self):
        for index, model in enumerate(("opus", "gemini-4-argon-medium",
                                       "opencode-go/claude-haiku-5-5")):
            files = foreman_session.Files(
                os.path.join(self.root, f"padded-{index}.json"))
            got = foreman_session.configure(
                files, self.lane, " " + model + " ", "auto")
            self.assertEqual(got["backend"],
                             foreman.choose_backend("auto", model))

    def start_send(self, state, fake, text):
        send = subprocess.Popen(fixture.session_argv(state, fake, text),
                                env=self.environ)
        # Cleanups run last first: a fake that a failed test left on a fifo
        # goes on before the wait for a send whose turn it may be.
        self.addCleanup(send.wait)
        self.addCleanup(fixture.unblock, fake)
        return send

    @staticmethod
    def blocks(prompt):
        """The (header, text) of each message of a turn's prompt."""
        return [tuple(block.split("\n", 1)) for block in prompt.split("\n\n")]

    def send(self, state, fake, *text):
        """Runs one call to the end; a call that does not end is a failure."""
        try:
            return subprocess.run(
                fixture.session_argv(state, fake, *text), env=self.environ,
                capture_output=True, text=True,
                timeout=fixture.HANG_GUARD_SECONDS)
        except subprocess.TimeoutExpired:
            self.fail(f"the call {text!r} waited for the running turn")

    def lock_turn(self, state):
        """Takes the turn lock (fcntl F_SETLKW) as a file; closing it frees
        the lock."""
        turn = open(state + ".turn", "a", encoding="utf-8")
        self.addCleanup(turn.close)
        taker = threading.Thread(
            target=fcntl.lockf, args=(turn, fcntl.LOCK_EX), daemon=True)
        taker.start()
        taker.join(fixture.HANG_GUARD_SECONDS)
        self.assertFalse(taker.is_alive(), "the turn lock was never freed")
        return turn

    def test_files_has_the_inbox_layout_of_inbox_paths(self):
        # A foreman's inbox, counter, lock and drain log are where
        # inbox.Paths puts Main's: the layout is written once, in inbox.py.
        state = os.path.join(self.root, "d.json")
        paths = vars(inbox.Paths(state))
        files = foreman_session.Files(state)
        self.assertEqual({name: getattr(files, name, None) for name in paths},
                         paths)

    def test_a_turn_is_stamped_at_its_start_and_end_in_the_turn_log(self):
        # Measurement (F949) needs each turn's span on every backend: a
        # Claude result line carries no time, and opencode marks no turn.
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        with open(state, encoding="utf-8") as f:
            saved = json.load(f)
        environ = dict(self.environ, DCFS_TURN_RESERVATION="turn-identity",
                       DCFS_COORDINATOR="owner")
        turn = foreman_session.Turn(files, saved, environ,
                                    {"claude": fake})

        result = turn.run("m1", saved["session"], None)

        self.assertIsNone(result.error)
        with open(files.turns, encoding="utf-8") as stream:
            events = [json.loads(line) for line in stream
                      if line.startswith("{")]
        marks = [event for event in events if event.get("type") == "dcfs_turn"]

        self.assertEqual([mark["event"] for mark in marks], ["start", "end"])
        self.assertEqual(events[0], marks[0])
        self.assertEqual(events[-1], marks[-1])
        self.assertLessEqual(marks[0]["timestamp"], marks[1]["timestamp"])
        self.assertEqual(marks[1]["returncode"], 0)
        for mark in marks:
            self.assertEqual(mark["reservation"], "turn-identity")
            self.assertEqual(mark["coordinator"], "owner")
            self.assertEqual(mark["coordinator_state"], state)
            self.assertEqual(mark["model"], saved["model"])
            self.assertEqual(mark["backend"], "claude")

    def test_a_turn_stamps_the_origins_of_the_messages_it_reads(self):
        # Chain funding (Main 393) links a turn to the turns and jobs whose
        # messages started it: Brooks's dispatch, a worker's completion.
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        with open(state, encoding="utf-8") as f:
            saved = json.load(f)
        origins = [{"sender": "brooks", "turn": "turn-b", "job": None},
                   {"sender": "gray", "turn": "turn-g", "job": "run-7"}]
        environ = dict(self.environ, DCFS_TURN_RESERVATION="turn-identity",
                       DCFS_COORDINATOR="owner",
                       DCFS_TURN_ORIGINS=json.dumps(origins))
        turn = foreman_session.Turn(files, saved, environ, {"claude": fake})

        self.assertIsNone(turn.run("m1", saved["session"], None).error)

        with open(files.turns, encoding="utf-8") as stream:
            marks = [json.loads(line) for line in stream
                     if '"dcfs_turn"' in line]
        self.assertEqual(marks[0]["origins"], origins)

    def test_sends_return_while_a_turn_runs_and_are_read_in_send_order(self):
        state, fake = self.coordinator()
        fixture.hold_next_turn(fake)
        first = self.start_send(state, fake, "m1")
        fixture.wait_held(self, fake)
        # Sends from separate processes, one after another, while the
        # recipient's turn runs: none waits for it.
        for text in ("m2 from A", "m3 from B", "m4 from A"):
            self.assertEqual(self.send(state, fake, text).returncode, 0)
        fixture.release_turn(fake)
        self.assertEqual(first.wait(), 0)
        fixture.wait_drained(state)
        turns = [call["text"] for call in fixture.calls(fake)]
        self.assertIn("m1", turns[0])
        # The messages that landed during the turn stream into it, in
        # one or more writes; they are read in send order either way.
        later = "\n\n".join(turns[1:])
        positions = [later.index(text)
                     for text in ("m2 from A", "m3 from B", "m4 from A")]
        self.assertEqual(positions, sorted(positions), later)
        self.assertEqual(fixture.inbox_names(state), [])

    def test_a_message_sent_during_a_turn_is_read_by_the_same_drainer(self):
        state, fake = self.coordinator()
        fixture.hold_next_turn(fake)
        first = self.start_send(state, fake, "m1")
        fixture.wait_held(self, fake)
        # m2 is linked while the turn runs: its send returns first.
        second = self.start_send(state, fake, "m2")
        try:
            self.assertEqual(second.wait(fixture.HANG_GUARD_SECONDS), 0)
        except subprocess.TimeoutExpired:
            self.fail("the send of m2 waited for the running turn")
        fixture.release_turn(fake)
        self.assertEqual(first.wait(), 0)
        fixture.wait_drained(state)
        turn1, turn2 = fixture.calls(fake)
        self.assertIn("m1", turn1["text"])
        self.assertIn("m2", turn2["text"])
        # m2 streamed into the live turn (one CLI answered both messages):
        # one drainer ran it, and no sender did.
        self.assertEqual(turn1["ppid"], turn2["ppid"])
        self.assertNotIn(turn1["ppid"], (first.pid, second.pid))

    def test_a_message_sent_during_a_turn_is_streamed_into_the_running_cli(
            self):
        # A turn can last for hours; its inbox must not wait for it.
        state, fake = self.coordinator()
        fixture.hold_next_turn(fake)
        watch = fixture.watch_closes(self, os.path.dirname(fake))
        first = self.start_send(state, fake, "m1")
        fixture.wait_held(self, fake)
        self.assertEqual(self.send(state, fake, "m2").returncode, 0)
        # The held CLI has read m2 from its stdin, the turn still running.
        while len(fixture.received(fake)) < 2:
            fixture.wait_closed(self, watch, os.path.basename(fake) + ".recv")
        self.assertIn("m2", fixture.received(fake)[1])
        self.assertEqual(len(fixture.calls(fake)), 1)
        fixture.release_turn(fake)
        self.assertEqual(first.wait(), 0)
        fixture.wait_drained(state)
        turn1, turn2 = fixture.calls(fake)
        self.assertIn("m1", turn1["text"])
        self.assertIn("m2", turn2["text"])
        self.assertEqual(turn1["pid"], turn2["pid"])
        self.assertEqual(fixture.inbox_names(state), [])
        self.assertFalse(os.path.exists(state + ".mark"))

    def live_feed(self, stdin):
        """A LiveFeed on a state with one queued message; returns (feed,
        files)."""
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "late")
        feed = foreman_session.LiveFeed(files, set(), set())
        feed.stdin = stdin
        feed.armed = True
        return feed, files

    def test_a_write_to_a_cli_that_ended_leaves_the_message_and_the_mark(
            self):
        # The model's Unstream: the turn ended after the listing.
        stdin = tempfile.TemporaryFile("w+", encoding="utf-8")
        stdin.close()
        feed, files = self.live_feed(stdin)
        self.assertFalse(feed.deliver())
        self.assertEqual(len(fixture.inbox_names(files.state)), 1)
        self.assertFalse(os.path.exists(files.mark))
        self.assertIsNone(feed.stdin)

    def test_a_write_to_a_cli_that_ended_restores_the_old_mark(self):
        stdin = tempfile.TemporaryFile("w+", encoding="utf-8")
        stdin.close()
        feed, files = self.live_feed(stdin)
        with open(files.mark, "w", encoding="utf-8") as f:
            f.write("old\n")
        self.assertFalse(feed.deliver())
        with open(files.mark, encoding="utf-8") as f:
            self.assertEqual(f.read(), "old\n")

    def test_an_interactive_session_is_not_streamed_into(self):
        stdin = tempfile.TemporaryFile("w+", encoding="utf-8")
        self.addCleanup(stdin.close)
        feed, files = self.live_feed(stdin)
        self.set_mode(files.state, "interactive")
        self.assertFalse(feed.deliver())
        self.assertEqual(len(fixture.inbox_names(files.state)), 1)

    def streaming_feed(self, text="late"):
        """A LiveFeed on a pipe CLI with `text` queued and armed: (feed,
        files, read end of the CLI's stdin)."""
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, text)
        read, write = os.pipe()
        self.addCleanup(os.close, read)
        feed = foreman_session.LiveFeed(files, set(), set())
        feed.stdin = os.fdopen(write, "w", encoding="utf-8")
        self.addCleanup(feed.close)
        feed.armed = True
        return feed, files, read

    @staticmethod
    def echo(text):
        return {"type": "user", "message": {"role": "user", "content": text}}

    def test_stdin_stays_open_while_a_turn_holds_a_wakeup(self):
        # Review F1: a ScheduleWakeup turn ends with a result, and the CLI
        # lives on in its wakeup loop; with stdin closed a later message
        # waits for the loop, which is the incident of F534.
        state, fake = self.coordinator()
        fixture.set_mode(fake, "wake")
        watch = fixture.watch_closes(self, os.path.dirname(fake))
        first = self.start_send(state, fake, "m1")
        while not os.path.exists(fake + ".idle"):
            fixture.wait_closed(self, watch, os.path.basename(fake) + ".idle")
        self.assertEqual(self.send(state, fake, "m2").returncode, 0)
        while len(fixture.received(fake)) < 2:
            fixture.wait_closed(self, watch, os.path.basename(fake) + ".recv")
        self.assertIn("m2", fixture.received(fake)[1])
        # The held wakeup fires after m2's turn, with stdin open, and
        # schedules nothing. Nothing shows that it was the only one held,
        # so stdin stays open: a message sent now streams into the same CLI.
        while not os.path.exists(fake + ".fired"):
            fixture.wait_closed(self, watch,
                                os.path.basename(fake) + ".fired")
        self.assertEqual(self.send(state, fake, "m3").returncode, 0)
        while len(fixture.received(fake)) < 3:
            fixture.wait_closed(self, watch, os.path.basename(fake) + ".recv")
        turn1, turn2, turn3 = fixture.calls(fake)
        self.assertEqual({turn1["pid"], turn2["pid"]}, {turn3["pid"]})
        self.assertFalse(os.path.exists(fake + ".dropped"))
        # The CLI lives on in its wakeup loop until it is ended.
        os.kill(turn1["pid"], signal.SIGTERM)
        self.assertEqual(first.wait(fixture.HANG_GUARD_SECONDS), 0)
        fixture.wait_drained(state)
        self.assertEqual(fixture.inbox_names(state), [])

    def completions(self):
        """The reservation-complete calls admission was asked so far."""
        try:
            asked = self.asked()
        except FileNotFoundError:
            return []
        return [call for call in asked if call[0] == "reservation-complete"]

    def test_a_live_clis_reservation_completes_at_its_turns_result(self):
        # Main 666: a Claude CLI holding a wakeup lives on for
        # hours after the result that ends its admitted turn; completed only
        # at the CLI's exit, its reservation held a cold turn's charge all
        # that time.
        state, fake = self.coordinator()
        fixture.set_mode(fake, "wake")
        watch = fixture.watch_closes(self, self.root)
        first = self.start_send(state, fake, "m1")
        while not self.completions():
            fixture.wait_closed(self, watch,
                                os.path.basename(self.asked_path))
        # Completed while the CLI is still up in its wakeup loop.
        pid = fixture.calls(fake)[0]["pid"]
        os.kill(pid, 0)
        os.kill(pid, signal.SIGTERM)
        self.assertEqual(first.wait(fixture.HANG_GUARD_SECONDS), 0)
        fixture.wait_drained(state)
        # Once: a second completion at the exit moves the recorded end to
        # the exit (Ledger.complete keeps the later end).
        self.assertEqual(len(self.completions()), 1)

    @staticmethod
    def tool_turn(name):
        return {"type": "assistant", "message": {"role": "assistant",
                "content": [{"type": "tool_use", "id": "toolu_1",
                             "name": name, "input": {}}]}}

    @staticmethod
    def result_event():
        return {"type": "result", "is_error": False,
                "permission_denials": []}

    def test_stdin_stays_open_over_a_message_turn_while_a_wakeup_is_held(
            self):
        # The wakeup of a first turn is still held when a message turn that
        # schedules nothing ends: closing stdin there leaves the CLI in its
        # wakeup loop with no input, and the drainer waits for it (the
        # closeIdle bug of the model).
        feed, files, read = self.streaming_feed("m2")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tool_turn("ScheduleWakeup"))
        stream(feed, self.result_event())
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        stream(feed, self.echo(text))
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.stdin)
        # A turn that no message started and that schedules nothing is no
        # evidence that the wakeup fired (a finished background task starts
        # one too, a recurring timer fires again): stdin stays open.
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.stdin)

    # F823: the CLI's own system events carry `message` as a string (a
    # permission_denied has one), and the stream handlers did
    # `(event.get("message") or {}).get("content")` on it: AttributeError,
    # a dead drainer and a lost turn (twelve times, 2026-11-08).
    SYSTEM_EVENT = {"type": "system", "subtype": "permission_denied",
                    "message": "Permission for this tool use was denied."}

    def test_a_system_event_with_a_string_message_is_ignored(self):
        feed, files, read = self.streaming_feed("m2")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.SYSTEM_EVENT)
        stream(feed, self.result_event())
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        stream(feed, self.SYSTEM_EVENT)
        stream(feed, self.echo(text))
        stream(feed, self.result_event())
        self.assertIsNone(feed.stdin)

    def test_a_system_event_with_a_string_message_is_no_comply_refusal(self):
        self.assertEqual({}, foreman.comply_refusals(self.SYSTEM_EVENT))

    def held_feed(self):
        """A feed whose first turn scheduled a wakeup and streamed "m2":
        (feed, the text written to the CLI)."""
        feed, files, read = self.streaming_feed("m2")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tool_turn("ScheduleWakeup"))
        stream(feed, self.result_event())
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        return feed, text

    def test_an_error_result_keeps_stdin_open_while_a_wakeup_is_held(self):
        feed, text = self.held_feed()
        foreman_session.Turn.stream_event(feed, self.echo(text))
        foreman_session.Turn.stream_event(feed, {
            "type": "result", "is_error": True, "permission_denials": []})
        self.assertIsNotNone(feed.stdin)

    def test_two_results_of_an_unechoed_batch_keep_stdin_open_with_a_wakeup(
            self):
        feed, _ = self.held_feed()
        stream = foreman_session.Turn.stream_event
        stream(feed, self.result_event())
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.pending)
        self.assertIsNotNone(feed.stdin)

    def test_a_failed_result_is_reported_at_once_while_a_wakeup_is_held(
            self):
        feed, text = self.held_feed()
        stream = foreman_session.Turn.stream_event
        stream(feed, self.echo(text))
        with unittest.mock.patch.object(
                foreman_session, "report") as report:
            stream(feed, {"type": "result", "is_error": True,
                          "permission_denials": []})
        report.assert_called_once()
        self.assertIn("wakeup is held", report.call_args.args[0])
        self.assertIsNotNone(feed.stdin)

    def test_an_ack_that_fails_is_reported_at_once(self):
        feed, text = self.held_feed()
        with (unittest.mock.patch.object(
                foreman_session, "ack", side_effect=OSError("disk")),
                unittest.mock.patch.object(
                    foreman_session, "report") as report):
            foreman_session.Turn.stream_event(feed, self.echo(text))
        report.assert_called_once()
        self.assertIn("disk", report.call_args.args[0])

    def test_a_watcher_thread_that_cannot_start_ends_the_turn_with_an_error(
            self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        with open(state, encoding="utf-8") as f:
            saved = json.load(f)
        turn = foreman_session.Turn(files, saved, self.environ,
                                    {"claude": fake})
        feed = foreman_session.LiveFeed(files, set(), set())
        before = set(os.listdir("/proc/self/fd"))
        with unittest.mock.patch.object(
                foreman_session.threading.Thread, "start",
                side_effect=RuntimeError("can't start new thread")):
            result = turn.run("prompt", "sess-1", None, feed)
        self.assertIn("can't start new thread", result.error)
        self.assertEqual(set(os.listdir("/proc/self/fd")), before)

    def test_a_feed_that_cannot_attach_ends_the_turn_with_an_error(self):
        # The inbox is a file, so the watch cannot be set: the CLI is
        # killed, the turn reports it, and nothing was read.
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        with open(files.inbox, "w", encoding="utf-8"):
            pass
        with open(state, encoding="utf-8") as f:
            saved = json.load(f)
        turn = foreman_session.Turn(files, saved, self.environ,
                                    {"claude": fake})
        feed = foreman_session.LiveFeed(files, set(), set())
        result = turn.run("prompt", "sess-1", None, feed)
        self.assertIn(files.inbox, result.error)
        self.assertFalse(result.read)
        self.assertIsNone(feed.stdin)

    def test_a_watcher_that_fails_reports_it_and_closes_its_descriptor(
            self):
        feed, _, _ = self.streaming_feed("late")
        descriptor = os.open(os.devnull, os.O_RDONLY)
        feed.wake = os.pipe()
        self.addCleanup(os.close, feed.wake[0])
        self.addCleanup(os.close, feed.wake[1])
        with (unittest.mock.patch.object(
                foreman_session.select, "select",
                side_effect=OSError("boom")),
                unittest.mock.patch.object(
                    foreman_session, "report") as report):
            feed._watch(descriptor)
        report.assert_called_once_with("live delivery stopped: boom")
        with self.assertRaises(OSError):
            os.fstat(descriptor)

    def test_a_delivery_during_a_write_leaves_that_write_counted(self):
        # The CLI echoes the batch while its write call has not returned:
        # the echo delivers the next message, whose write ends first.
        feed, files, _ = self.streaming_feed("one")
        survived = []
        writes = []

        class Buffer:
            @staticmethod
            def write(data):
                writes.append(data)
                if len(writes) == 1:
                    foreman_session.queue(files, "two")
                    feed.replayed(json.loads(data.decode("utf-8"))[
                        "message"]["content"])
                    feed.result(True)
                    survived.append(feed.stdin is not None)

            @staticmethod
            def flush():
                pass

        class Stdin:
            buffer = Buffer()

            @staticmethod
            def close():
                pass

        feed.stdin = Stdin()
        self.assertTrue(feed.deliver())
        self.assertEqual(len(writes), 2)
        self.assertEqual(survived, [True])

    @staticmethod
    def turn_marks(state):
        """([(event, returncode)] of the dcfs_turn marks, the lines of
        STATE.turns.jsonl that are no mark); every mark is a whole line."""
        marks, others = [], []
        with open(state + ".turns.jsonl", encoding="utf-8") as f:
            text = f.read()
        assert text.endswith("\n"), text
        for line in text.splitlines():
            try:
                event = json.loads(line)
            except ValueError:
                event = None
            if isinstance(event, dict) and event.get("type") == "dcfs_turn":
                marks.append((event["event"], event.get("returncode")))
            else:
                others.append(line)
        return marks, others

    def run_turn(self, mode, *, raises=False, raise_on=1):
        state, fake = self.coordinator()
        fixture.set_mode(fake, mode)
        files = foreman_session.Files(state)
        with open(state, encoding="utf-8") as f:
            saved = json.load(f)
        turn = foreman_session.Turn(files, saved, self.environ,
                                    {"claude": fake})
        feed = foreman_session.LiveFeed(files, set(), set())
        if raises:
            with unittest.mock.patch.object(
                    foreman_session.Turn, "stream_event",
                    side_effect=[None] * (raise_on - 1) +
                    [RuntimeError("boom")]):
                with self.assertRaises(RuntimeError):
                    turn.run("prompt", "sess-1", None, feed)
        else:
            turn.run("prompt", "sess-1", None, feed)
        return state

    def test_an_unended_last_line_of_stdout_does_not_take_the_end_mark(self):
        state = self.run_turn("rawout")
        marks, others = self.turn_marks(state)
        self.assertEqual(marks, [("start", None), ("end", 0)])
        self.assertIn("no newline", others)

    def test_an_unended_stderr_does_not_take_the_next_start_mark(self):
        state = self.run_turn("rawerr")
        marks, others = self.turn_marks(state)
        self.assertEqual(marks, [("start", None), ("end", 1)])
        self.assertEqual(others[-1], "no newline")

    def test_a_turn_that_raises_after_its_start_still_ends_its_record(self):
        state = self.run_turn("ok", raises=True)
        marks, _ = self.turn_marks(state)
        self.assertEqual([event for event, _ in marks], ["start", "end"])
        self.assertIsNotNone(marks[1][1])

    def test_a_turn_that_raises_stops_its_feed(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        with open(state, encoding="utf-8") as f:
            saved = json.load(f)
        turn = foreman_session.Turn(files, saved, self.environ,
                                    {"claude": fake})
        feed = foreman_session.LiveFeed(files, set(), set())
        with unittest.mock.patch.object(
                foreman_session.Turn, "stream_event",
                side_effect=RuntimeError("boom")):
            with self.assertRaises(RuntimeError):
                turn.run("prompt", "sess-1", None, feed)
        self.assertIsNone(feed.thread)
        self.assertIsNone(feed.stdin)

    def test_an_attach_that_fails_leaks_no_descriptor(self):
        feed, _, _ = self.streaming_feed("late")
        feed.stdin = None
        before = set(os.listdir("/proc/self/fd"))
        with unittest.mock.patch.object(
                foreman_session.os, "pipe", side_effect=OSError("full")):
            with self.assertRaises(OSError):
                feed.attach(None)
        self.assertEqual(set(os.listdir("/proc/self/fd")), before)

    def test_the_echo_of_the_first_prompt_acks_no_streamed_batch(self):
        # Review F2: the first prompt's echo arms the feed, which may
        # stream a batch at once; the same event must not ack that batch.
        feed, files, read = self.streaming_feed("late")
        result = foreman_session.Outcome()
        foreman_session.Turn.acknowledge(result, lambda: None, feed)
        self.assertIsNotNone(feed.pending)
        foreman_session.Turn.stream_event(feed, self.echo("first prompt"))
        self.assertEqual(len(fixture.inbox_names(files.state)), 1)
        self.assertTrue(os.path.exists(files.mark))

    def test_only_the_echo_of_the_streamed_message_acks_it(self):
        # Review F3: claude also replays messages it did not get from
        # stdin (a finished background task); only the written text counts.
        feed, files, read = self.streaming_feed("late")
        feed.deliver()
        written = os.read(read, 1 << 16).decode("utf-8")
        text = json.loads(written)["message"]["content"]
        foreman_session.Turn.stream_event(
            feed, self.echo("<task-notification>done</task-notification>"))
        self.assertEqual(len(fixture.inbox_names(files.state)), 1)
        foreman_session.Turn.stream_event(feed, self.echo(text))
        self.assertEqual(fixture.inbox_names(files.state), [])
        self.assertFalse(os.path.exists(files.mark))

    def test_a_real_claude_replays_the_streamed_text_and_a_tool_result_not(
            self):
        # Recorded from claude 2.1.x (claude-haiku-5-5, stream-json in and
        # out, --replay-user-messages): a first message that runs a tool, a
        # second one written while it runs. The replay of each carries
        # isReplay and the text written; the tool result is a user event
        # whose content is a list; the second message joined the first
        # turn, so one result ends both.
        feed, files, read = self.streaming_feed("TWO")
        feed.deliver()
        os.read(read, 1 << 16)
        with open(os.path.join(TESTDATA, "claude_stream_replay.jsonl"),
                  encoding="utf-8") as f:
            events = [json.loads(line) for line in f]
        replays = [e for e in events if e.get("isReplay")]
        self.assertEqual(len(replays), 2)
        feed.pending = (feed.pending[0], feed.pending[1],
                        replays[1]["message"]["content"])
        for event in events:
            if event is replays[1]:
                self.assertEqual(len(fixture.inbox_names(files.state)), 1)
            foreman_session.Turn.stream_event(feed, event)
            if event is replays[1]:
                self.assertEqual(fixture.inbox_names(files.state), [])
        self.assertIsNone(feed.stdin)

    def test_a_missing_echo_neither_hangs_the_turn_nor_loses_the_message(
            self):
        # Review F4 and F5: the CLI answers a streamed message without
        # replaying it. The result ends stdin, the batch is not acked and
        # the next turn reads it as one that may repeat.
        state, fake = self.coordinator()
        fixture.set_mode(fake, "noecho")
        fixture.hold_next_turn(fake)
        watch = fixture.watch_closes(self, os.path.dirname(fake))
        first = self.start_send(state, fake, "m1")
        fixture.wait_held(self, fake)
        self.assertEqual(self.send(state, fake, "m2").returncode, 0)
        while len(fixture.received(fake)) < 2:
            fixture.wait_closed(self, watch, os.path.basename(fake) + ".recv")
        fixture.release_turn(fake)
        try:
            self.assertEqual(first.wait(fixture.HANG_GUARD_SECONDS), 0)
        except subprocess.TimeoutExpired:
            self.fail("the turn waited for an echo that never came")
        fixture.wait_drained(state)
        calls = fixture.calls(fake)
        self.assertIn("m2", calls[-1]["text"])
        self.assertIn(MAY_REPEAT, calls[-1]["text"])
        self.assertEqual(fixture.inbox_names(state), [])

    def test_a_write_that_blocks_does_not_hold_the_feed_lock(self):
        # Review F6: a full pipe blocks the watcher's write; the stdout
        # loop needs the lock to read the CLI's events, which is what would
        # free the CLI to read stdin.
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        read, write = os.pipe()
        os.set_blocking(write, False)
        try:
            while True:
                os.write(write, b"x" * 4096)
        except BlockingIOError:
            pass
        os.set_blocking(write, True)
        feed = foreman_session.LiveFeed(files, set(), set())
        feed.attach(os.fdopen(write, "w", encoding="utf-8"))
        # Cleanups run last first: closing the read end fails the blocked
        # write, so that finish can join the watcher.
        self.addCleanup(feed.finish)
        self.addCleanup(os.close, read)
        feed.armed = True
        foreman_session.queue(files, "late")
        self.assertTrue(feed.writing.wait(fixture.HANG_GUARD_SECONDS))
        got = feed.lock.acquire(timeout=fixture.HANG_GUARD_SECONDS)
        if got:
            feed.lock.release()
        self.assertTrue(got, "the feed lock was held by a blocked write")

    def test_an_ack_that_fails_is_not_streamed_again_at_once(self):
        # A failed ack sets ack_error; the batch is not streamed again at once.
        feed, files, read = self.streaming_feed("late")
        feed.deliver()
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        with unittest.mock.patch.object(
                foreman_session, "ack", side_effect=OSError("disk")):
            foreman_session.Turn.stream_event(feed, self.echo(text))
        self.assertIsNotNone(feed.ack_error)
        os.set_blocking(read, False)
        with self.assertRaises(BlockingIOError):
            os.read(read, 1 << 16)
        self.assertTrue(feed.unread)

    def test_a_result_with_permission_denials_ends_stdin(self):
        # Review F9: claude_turn_error counts denials as a failed turn.
        feed, files, read = self.streaming_feed("late")
        foreman_session.Turn.stream_event(feed, {
            "type": "result", "is_error": False,
            "permission_denials": [{"tool_name": "Bash"}]})
        self.assertIsNone(feed.stdin)
        self.assertEqual(len(fixture.inbox_names(files.state)), 1)

    # F1078: a claude CLI with a background task (a bash command run in the
    # background, a Monitor) does not exit when its stdin ends; it takes
    # turns from the task's notification. A drainer that ended stdin at a
    # result while one was running never streamed a later message (Church
    # and Fagan, 2026-11-18: 12 and 1 messages undelivered,
    # docs/plan/followups/F1078.tsv). The stream names the tasks: a `system`
    # event, background_tasks_changed, lists those running each time the set
    # changes, and an empty list once none is (tools/agents/README.md,
    # "the stream says what is running"). A child of the CLI that is no task
    # (an MCP server) is in no such list, so it never holds stdin open.
    @staticmethod
    def tasks_event(*task_ids):
        """The system event that lists the background tasks running."""
        return {"type": "system", "subtype": "background_tasks_changed",
                "tasks": [{"task_id": task_id, "run_id": "r1",
                           "task_type": "local_bash",
                           "description": "a background command"}
                          for task_id in task_ids]}

    def test_a_failed_result_keeps_stdin_open_while_a_task_runs(self):
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event("b1"))
        with unittest.mock.patch.object(
                foreman_session, "report") as report:
            stream(feed, {"type": "result", "is_error": False,
                          "permission_denials": [{"tool_name": "Bash"}]})
        self.assertIsNotNone(feed.stdin)
        self.assertIn("background", report.call_args.args[0])

    def test_an_idle_result_keeps_stdin_open_while_a_task_runs(self):
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event("b1"))
        stream(feed, self.result_event())
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        stream(feed, self.echo(text))
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.stdin)
        # A message landing after the turn still streams.
        foreman_session.queue(files, "later")
        self.assertTrue(feed.deliver())
        self.assertIn("later", json.loads(os.read(
            read, 1 << 16).decode("utf-8"))["message"]["content"])

    def test_a_batch_never_echoed_keeps_stdin_open_while_a_task_runs(self):
        # The result that finds a streamed batch still not echoed after a
        # whole turn (the second one after the write) ends stdin only when
        # nothing is held, a running task included.
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event("b1"))
        stream(feed, self.result_event())
        stream(feed, self.result_event())
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.pending)
        self.assertIsNotNone(feed.stdin)

    def test_stdin_ends_once_the_stream_lists_no_task(self):
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event("b1", "b2"))
        stream(feed, self.result_event())
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        stream(feed, self.echo(text))
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.stdin)
        # One task of two ended: one is still held.
        stream(feed, self.tasks_event("b2"))
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.stdin)
        # The last task ends during a turn that a message started: the
        # list alone ends nothing, the turn's result does.
        foreman_session.queue(files, "more")
        self.assertTrue(feed.deliver())
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        stream(feed, self.echo(text))
        stream(feed, self.tasks_event())
        self.assertIsNotNone(feed.stdin)
        stream(feed, self.result_event())
        self.assertIsNone(feed.stdin)

    def test_a_stream_that_lists_no_task_ends_stdin_at_a_result(self):
        # What holds a CLI open besides a task or a timer (a stdio MCP
        # server is a child of the CLI for its whole life) is not counted:
        # a drainer that counted every child would never end the turn.
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event())
        stream(feed, self.result_event())
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        stream(feed, self.echo(text))
        stream(feed, self.result_event())
        self.assertIsNone(feed.stdin)

    def idle_with_task(self, held=False):
        """A feed whose last turn ended while the stream listed task b1."""
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event("b1"))
        if held:
            feed.timer()
        stream(feed, self.result_event())
        text = json.loads(os.read(read, 1 << 16).decode("utf-8"))[
            "message"]["content"]
        stream(feed, self.echo(text))
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.stdin)
        return feed

    def test_stdin_ends_when_the_list_empties_between_turns(self):
        # A list that goes empty with no end announced (the model's Wake):
        # no turn and no result follow it, so the drainer would hold stdin
        # open for ever (the model's IdleEnds).
        feed = self.idle_with_task()
        foreman_session.Turn.stream_event(feed, self.tasks_event())
        self.assertIsNone(feed.stdin)

    def test_stdin_stays_open_when_the_list_empties_during_a_turn(self):
        # The turn's own result ends stdin: the turn is still running.
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event("b1"))
        stream(feed, self.tasks_event())
        self.assertIsNotNone(feed.stdin)

    # A task that ends while the CLI is idle is followed by a turn: the
    # CLI's own, from the notification, or one a batch the drainer streamed
    # started. In the recorded streams (CLI 2.1.309 to 2.1.325,
    # docs/plan/notes/f1078-stream/captures/idle_order.txt) an announced end
    # (task_updated with patch.status completed, killed or failed, or a
    # task_notification) comes before the empty list and an init, the
    # turn's start, after it. The tests also run the notification after the
    # list, which the capture does not count. Ending stdin at the empty list
    # would cut that turn's start off its input.
    @staticmethod
    def system_event(subtype, **fields):
        return dict(fields, type="system", subtype=subtype)

    def task_ends(self, feed, status="completed", notified_first=True):
        """The events of a task ending while the CLI is idle."""
        stream = foreman_session.Turn.stream_event
        stream(feed, self.system_event(
            "task_updated", task_id="b1", patch={"status": status}))
        if notified_first:
            stream(feed, self.system_event(
                "task_notification", task_id="b1", status=status))
        stream(feed, self.tasks_event())
        if not notified_first:
            stream(feed, self.system_event(
                "task_notification", task_id="b1", status=status))

    def stdin_stays_for_the_turn(self, status, notified_first):
        feed = self.idle_with_task()
        self.task_ends(feed, status, notified_first)
        self.assertIsNotNone(feed.stdin)
        # The turn starts, and its result ends stdin.
        stream = foreman_session.Turn.stream_event
        stream(feed, self.system_event("init"))
        self.assertIsNotNone(feed.stdin)
        stream(feed, self.result_event())
        self.assertIsNone(feed.stdin)

    def test_stdin_stays_open_for_the_turn_a_completed_task_starts(self):
        self.stdin_stays_for_the_turn("completed", True)

    def test_stdin_stays_open_when_the_list_precedes_the_notification(self):
        self.stdin_stays_for_the_turn("completed", False)

    def test_stdin_stays_open_for_the_turn_a_killed_task_starts(self):
        self.stdin_stays_for_the_turn("killed", True)

    def test_stdin_stays_open_for_the_turn_a_failed_task_starts(self):
        self.stdin_stays_for_the_turn("failed", False)

    def test_a_turn_the_cli_starts_is_a_turn_in_flight(self):
        # No batch was written, so only its init tells that it runs.
        feed = self.idle_with_task()
        stream = foreman_session.Turn.stream_event
        stream(feed, self.system_event("init"))
        stream(feed, self.tasks_event())
        self.assertIsNotNone(feed.stdin)
        stream(feed, self.result_event())
        self.assertIsNone(feed.stdin)

    def test_a_task_update_that_ends_nothing_announces_no_turn(self):
        feed = self.idle_with_task()
        foreman_session.Turn.stream_event(feed, self.system_event(
            "task_updated", task_id="b1", patch={"is_backgrounded": True}))
        foreman_session.Turn.stream_event(feed, self.tasks_event())
        self.assertIsNone(feed.stdin)

    def test_stdin_stays_open_when_the_list_empties_over_a_wakeup(self):
        feed = self.idle_with_task(held=True)
        foreman_session.Turn.stream_event(feed, self.tasks_event())
        self.assertIsNotNone(feed.stdin)

    def test_the_list_empties_while_a_message_waits_on_its_echo(self):
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event("b1"))
        stream(feed, self.result_event())
        self.assertIsNotNone(feed.pending)
        stream(feed, self.tasks_event())
        self.assertIsNotNone(feed.stdin)

    def test_a_task_entry_with_no_string_id_is_no_task(self):
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, {"type": "system", "subtype": "background_tasks_changed",
                      "tasks": [{"run_id": "r1"}, {"task_id": ["b0"]}, 5,
                                {"task_id": "b1"}]})
        self.assertEqual(feed.tasks, frozenset(["b1"]))

    def test_a_task_list_that_is_no_list_lists_no_task(self):
        feed, files, read = self.streaming_feed("late")
        stream = foreman_session.Turn.stream_event
        stream(feed, self.tasks_event("b1"))
        stream(feed, {"type": "system", "subtype": "background_tasks_changed",
                      "tasks": "b1"})
        self.assertEqual(feed.tasks, frozenset())

    @staticmethod
    def refusal_result(tool_use_id="t1", text=None):
        """The user event of a tool_result that a hook refused."""
        return {"type": "user", "message": {"role": "user", "content": [{
            "type": "tool_result", "is_error": True,
            "tool_use_id": tool_use_id,
            "content": text or "PreToolUse:Bash hook error: "
            "[bash_guard.py]: bash_guard: refused "
            "(rule-no-direct-test-run, see x.md): no. Fix: use bazel "
            "test.\n"}]}}

    def hard_after(self, event):
        """Whether the result event after `event` ends the turn."""
        feed, files, read = self.streaming_feed("late")
        foreman_session.Turn.stream_event(feed, event)
        foreman_session.Turn.stream_event(feed, {
            "type": "result", "is_error": False,
            "permission_denials": [{"tool_name": "Bash",
                                    "tool_use_id": "t1"}]})
        return feed.stdin is None

    def test_a_bash_guard_refusal_without_a_fix_is_a_hard_denial(self):
        self.assertTrue(self.hard_after(self.refusal_result(
            text="PreToolUse:Bash hook error: [bash_guard.py]: "
            "bash_guard: refused (rule-x, see x.md): no.\n")))

    def test_bash_guard_text_without_the_hook_prefix_is_hard(self):
        self.assertTrue(self.hard_after(self.refusal_result(
            text="the file says bash_guard: refused (rule-x, see x.md): "
            "no. Fix: yes.\n")))

    def test_a_comply_refusal_in_list_content_is_a_comply_refusal(self):
        event = self.refusal_result()
        block = event["message"]["content"][0]
        block["content"] = [{"type": "text", "text": block["content"]},
                            "not a part"]
        self.assertFalse(self.hard_after(event))

    def test_a_comply_refusal_does_not_fail_the_turn(self):
        # Main 91: bash_guard names the permitted alternative; the agent
        # goes on, so stdin stays open for the next message.
        feed, files, read = self.streaming_feed("late")
        foreman_session.Turn.stream_event(feed, self.refusal_result())
        foreman_session.Turn.stream_event(feed, {
            "type": "result", "is_error": False,
            "permission_denials": [{"tool_name": "Bash",
                                    "tool_use_id": "t1"}]})
        self.assertIsNotNone(feed.stdin)

    def test_a_denial_beside_a_comply_refusal_still_fails_the_turn(self):
        feed, files, read = self.streaming_feed("late")
        foreman_session.Turn.stream_event(feed, self.refusal_result())
        foreman_session.Turn.stream_event(feed, {
            "type": "result", "is_error": False,
            "permission_denials": [
                {"tool_name": "Bash", "tool_use_id": "t1"},
                {"tool_name": "Write", "tool_use_id": "t2"}]})
        self.assertIsNone(feed.stdin)

    def test_a_refusal_of_another_hook_is_a_hard_denial(self):
        feed, files, read = self.streaming_feed("late")
        foreman_session.Turn.stream_event(feed, self.refusal_result(
            text="PreToolUse:Bash hook error: some other hook said no\n"))
        foreman_session.Turn.stream_event(feed, {
            "type": "result", "is_error": False,
            "permission_denials": [{"tool_name": "Bash",
                                    "tool_use_id": "t1"}]})
        self.assertIsNone(feed.stdin)

    def test_a_refusal_without_is_error_is_a_hard_denial(self):
        event = self.refusal_result()
        event["message"]["content"][0]["is_error"] = False
        feed, files, read = self.streaming_feed("late")
        foreman_session.Turn.stream_event(feed, event)
        foreman_session.Turn.stream_event(feed, {
            "type": "result", "is_error": False,
            "permission_denials": [{"tool_name": "Bash",
                                    "tool_use_id": "t1"}]})
        self.assertIsNone(feed.stdin)

    def test_a_comply_refusal_is_logged_and_the_batch_is_acked_once(self):
        state, fake = self.coordinator()
        fixture.set_mode(fake, "comply")

        done = self.send(state, fake, "m1")

        self.assertEqual(done.returncode, 0, done.stderr)
        fixture.wait_drained(state)
        log = fixture.drain_log(state)
        self.assertIn(
            "comply refusal rule-no-direct-test-run, turn continues", log)
        self.assertNotIn("permission denied", log)
        self.assertEqual(fixture.inbox_names(state), [])
        self.assertEqual(len(fixture.calls(fake)), 1)

    def test_a_real_denial_beside_a_comply_refusal_is_reported(self):
        state, fake = self.coordinator()
        fixture.set_mode(fake, "complymix")

        self.send(state, fake, "m1")
        fixture.wait_drained(state)

        log = fixture.drain_log(state)
        self.assertIn("permission denied: Write", log)
        self.assertNotIn("permission denied: Bash", log)
        self.assertIn(
            "comply refusal rule-no-direct-test-run, turn continues", log)

    def drain(self, files, lock, bins, batches=1):
        """Runs foreman_session.drain, which loops while messages wait, and
        stops it by count where a drain that never empties the inbox would
        hang: the ack must have deleted what it was given when it returns,
        and the drainer may run at most `batches` turns."""
        real_ack = foreman_session.ack
        real_run = foreman_session.run_batch
        turns = []

        def ack(files, names, legacy):
            real_ack(files, names, legacy)
            left = [name for name in names
                    if os.path.exists(os.path.join(files.inbox, name))]
            self.assertEqual([], left, "the ack left messages in the inbox")

        def run_batch(*args, **kwargs):
            turns.append(1)
            self.assertLessEqual(len(turns), batches, "the drainer reran")
            return real_run(*args, **kwargs)

        with unittest.mock.patch.object(foreman_session, "ack", ack), \
                unittest.mock.patch.object(
                    foreman_session, "run_batch", run_batch):
            foreman_session.drain(files, lock, self.environ, bins)

    # An interactive session (a live session of russ's, F-row of message
    # 206): its state file says so, and no drainer writes to it.

    def set_mode(self, state, mode):
        # Test-only: a plain write; russ's hand procedure writes atomically.
        with open(state, encoding="utf-8") as f:
            saved = json.load(f)
        if mode is None:
            saved.pop("mode", None)
        else:
            saved["mode"] = mode
        with open(state, "w", encoding="utf-8") as f:
            json.dump(saved, f)

    def test_a_send_to_an_interactive_session_is_queued_for_its_hooks(self):
        # F1299: the live session's hooks read its inbox (tell.py --hook),
        # so the send queues as for a headless one and starts no turn;
        # tell.py says who reads it.
        state, fake = self.coordinator()
        self.set_mode(state, "interactive")

        done = self.send(state, fake, "m1")

        self.assertEqual((done.returncode, done.stderr), (0, ""))
        fixture.wait_drained(state)
        self.assertEqual(fixture.calls(fake), [])
        self.assertEqual(fixture.inbox_texts(state), ["m1"])

    def test_a_sweep_leaves_messages_queued_before_the_mark(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "m1")
        self.set_mode(state, "interactive")

        done = self.send(state, fake)

        self.assertEqual(done.returncode, 0, done.stderr)
        fixture.wait_drained(state)
        self.assertEqual(fixture.calls(fake), [])
        self.assertEqual(len(fixture.inbox_names(state)), 1)

    def test_messages_kept_for_an_interactive_session_are_read_once_headless(
            self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "m1")
        foreman_session.queue(files, "m2")
        self.set_mode(state, "interactive")
        self.send(state, fake)
        self.set_mode(state, None)

        self.send(state, fake)
        fixture.wait_drained(state)

        turn, = fixture.calls(fake)
        self.assertLess(turn["text"].index("m1"), turn["text"].index("m2"))
        self.assertEqual(fixture.inbox_names(state), [])

    def refuse(self, word="refuse"):
        with open(self.verdict, "w", encoding="utf-8") as f:
            f.write(word)

    def asked(self):
        with open(self.asked_path, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def test_a_refused_batch_stays_queued_and_the_state_says_why(self):
        state, fake = self.coordinator()
        self.refuse()

        done = self.send(state, fake, "m1")

        self.assertEqual(done.returncode, 0, done.stderr)
        fixture.wait_drained(state)
        self.assertEqual(fixture.calls(fake), [])
        self.assertEqual(len(fixture.inbox_names(state)), 1)
        self.assertFalse(os.path.exists(state + ".mark"))
        with open(state + ".deferred", encoding="utf-8") as f:
            deferred = json.load(f)
        self.assertIn("Claude week budget", deferred["reason"])
        self.assertEqual(
            self.asked()[0][:5],
            ["check", "--model", "claude", "--priority", "3"])

    def test_a_sweep_runs_a_deferred_batch_once_admission_admits(self):
        state, fake = self.coordinator()
        self.refuse()
        self.send(state, fake, "m1")
        fixture.wait_drained(state)
        os.unlink(self.verdict)

        self.send(state, fake)
        fixture.wait_drained(state)

        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])
        self.assertEqual(fixture.inbox_names(state), [])
        self.assertFalse(os.path.exists(state + ".deferred"))

    def test_a_sweep_that_is_refused_again_asks_once_and_defers_again(self):
        state, fake = self.coordinator()
        self.refuse()
        self.send(state, fake, "m1")
        fixture.wait_drained(state)

        self.send(state, fake)
        fixture.wait_drained(state)

        self.assertEqual(len(self.asked()), 2)
        self.assertEqual(len(fixture.inbox_names(state)), 1)
        self.assertTrue(os.path.exists(state + ".deferred"))

    def test_a_deciding_message_asks_admission_as_deciding(self):
        state, fake = self.coordinator()

        done = subprocess.run(
            fixture.session_argv(state, fake, "land it", "--deciding"),
            env=self.environ, capture_output=True, text=True,
            timeout=fixture.HANG_GUARD_SECONDS)

        self.assertEqual(done.returncode, 0, done.stderr)
        fixture.wait_drained(state)
        self.assertIn("--deciding", self.asked()[0])
        turn, = fixture.calls(fake)
        self.assertIn(foreman_session.DECIDING + "land it", turn["text"])

    def test_deciding_between_the_state_file_and_the_message_is_refused(self):
        # Older argparse refuses this order with "unrecognized arguments"
        # and a newer one accepts it, so the order is checked here, not
        # left to the interpreter: the producers put the flag first.
        for argv in (["s.json", "--deciding", "m"],
                     ["s.json", "--decid", "m"],
                     ["--decid", "s.json", "m"],
                     ["s.json", "--deciding", "--", "m"]):
            with self.assertRaises(SystemExit), \
                    contextlib.redirect_stderr(io.StringIO()):
                foreman_session.parse_args(argv)
        for argv in (["--deciding", "s.json", "m"],
                     ["--deciding", "s.json", "--", "m"],
                     ["s.json", "m", "--deciding"]):
            parsed = foreman_session.parse_args(argv)
            self.assertEqual((parsed.deciding, parsed.message),
                             (True, "m"))

    def test_a_request_for_a_land_or_a_review_is_deciding_by_its_form(self):
        # What the foremen send today (Lamport, msg 183): the first line
        # alone decides, whatever the case.
        for first in ("GATE: bazel-test lane-3 abc123",
                      "gate: land lane-3 abc123",
                      "Ready for your Opus round on lane-3 abc123",
                      "ready for review: quota-x tip abc",
                      "Review request: lane-3 abc",
                      "LAND REQUEST: lane-3 abc",
                      "land order: quota-x"):
            self.assertTrue(foreman_session.is_deciding(first + "\nmore"),
                            first)
            self.assertTrue(foreman_session.is_deciding(first), first)
        self.assertTrue(foreman_session.is_deciding(
            foreman_session.DECIDING + "anything"))

    def test_the_head_of_a_message_reaches_its_first_non_blank_line(self):
        # No byte count decides how much of a message is read: the blank
        # lines before the first one may be of any length.
        for text, deciding in (("\n" * 900 + "GATE: x lane-3\nmore", True),
                               ("\n" * 900 + "status\nGATE: x", False),
                               ("GATE: " + "x" * 5000, True)):
            head = foreman_session.head_of(io.StringIO(text))
            self.assertEqual(foreman_session.is_deciding(head), deciding)
            self.assertLessEqual(len(head), len(text))

    def test_the_first_non_blank_line_decides(self):
        self.assertTrue(foreman_session.is_deciding("\n \n  GATE: x lane-3"))
        self.assertFalse(foreman_session.is_deciding("\n\nstatus\nGATE: x"))

    def test_a_form_in_the_body_of_a_message_is_not_deciding(self):
        report = ("status of lane-3\nthe build is green\nnothing to land\n"
                  "waiting\nready for review\nGATE: not a request\n")
        for text in (report, "", "gated", "We are ready for review",
                     "reviewing, ready for", "land the plane"):
            self.assertFalse(foreman_session.is_deciding(text), text)

    def test_a_gate_request_asks_admission_as_deciding(self):
        # Called in this process: a drainer started from a lane re-executes
        # main's copy of foreman_session.py (reload_from_main), which has no
        # forms until this change has landed.
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        name = foreman_session.queue(files, "GATE: bazel-test lane-3 abc1")

        why = foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        self.assertIsNone(why)
        self.assertIn("--deciding", self.asked()[0])

    def test_a_form_after_a_name_or_gate_as_a_word_in_the_first_line_decides(
            self):
        # Main, 2026-11-09: "Hoare (tests): GATE for the rows-only branch"
        # sat behind a deferral.
        for text in ("Hoare (tests): GATE for the rows-only branch",
                     "Hoare (tests): review request: lane-3 abc1",
                     "Gray (identity): Land order: lane-4",
                     "Hoare: ready for review lane-3",
                     "the GATE is red on lane-3\nbody"):
            self.assertTrue(foreman_session.is_deciding(text), text)
        for text in ("Hoare (tests): the aggregate is green",
                     "Hoare (tests): gated rows\nGATE for lane-3",
                     "Hoare (tests): please gate lane-3",
                     "we are ready for review (Hoare)"):
            self.assertFalse(foreman_session.is_deciding(text), text)

    def role_environment(self, name="foreman-26.session.json", roster=None):
        """A state file named `name` (foreman 26's, Hamming's, by default), a
        roster naming Church, Hamming and Kleinrock (foreman 14, 26 and 23)
        unless `roster` holds the table's text, and a roles table that lists
        Hamming as deciding."""
        roster_path = os.path.join(self.root, "efforts.md")
        if roster is None:
            roster = ("| rules | Church (foreman-14; split out) |\n"
                      "| lands | Hamming (foreman-26; reviews) |\n"
                      "| models | Kleinrock (foreman-23; models) |\n")
        with open(roster_path, "w", encoding="utf-8") as f:
            f.write(roster)
        roles = os.path.join(self.root, "roles.toml")
        with open(roles, "w", encoding="utf-8") as f:
            f.write('deciding = ["Hamming"]\n')
        for attr, path in (("DEFAULT_EFFORTS", roster_path),
                           ("DEFAULT_ROLES", roles)):
            patcher = unittest.mock.patch.object(foreman_session, attr, path)
            patcher.start()
            self.addCleanup(patcher.stop)
        state = os.path.join(self.root, name)
        fixture.save_state(state, self.lane, "claude", session=True)
        return foreman_session.Files(state)

    def test_a_coordinator_that_is_deciding_by_role_asks_as_deciding(self):
        files = self.role_environment()
        name = foreman_session.queue(files, "status of lane-3")

        why = foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        self.assertIsNone(why)
        self.assertIn("--deciding", self.asked()[0])

    def test_another_coordinator_does_not_ask_as_deciding(self):
        files = self.role_environment("foreman-14.session.json")
        name = foreman_session.queue(files, "status of lane-3")

        foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        self.assertNotIn("--deciding", self.asked()[0])

    def test_a_turn_asks_admission_as_the_coordinator_the_roster_names(self):
        for state_name, want in (("foreman-26.session.json", "hamming"),
                                 ("foreman-14.session.json", "church")):
            files = self.role_environment(state_name)
            name = foreman_session.queue(files, "status of lane-3")
            foreman_session.admission_refusal(
                files, {"backend": "claude"}, [name], self.environ, claims=[])

            asked = self.asked()[-1]

            self.assertEqual(asked[asked.index("--coordinator") + 1], want)

    def test_a_turn_asks_admission_with_no_flag_of_a_rule_before_the_quota(self):
        # F1276: admission.py no longer accepts the flags of the rules
        # before the quota rule, so the check names none of them.
        files = self.role_environment("foreman-26.session.json")
        name = foreman_session.queue(files, "status of lane-3")
        foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        asked = self.asked()[-1]

        for flag in ("--queued-at", "--queued", "--dispatching-turn",
                     "--cost-bound-points", "--cost-measurements",
                     "--work-expiry", "--service-seconds",
                     "--queued-from-sessions", "--session-state",
                     "--chain-from", "--efforts", "--deferred-launches"):
            self.assertNotIn(flag, asked, flag)

    def test_a_turn_asks_admission_with_the_other_sessions_queued_turns(self):
        # Turns waiting in the other inboxes are the queued work the
        # scarcity witness weighs (F941); the turn's own session is not
        # queued work against itself.
        files = self.role_environment("foreman-26.session.json")
        name = foreman_session.queue(files, "status of lane-3")
        foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        asked = self.asked()[-1]

        self.assertEqual(
            asked[asked.index("--queued-from-sessions") + 1],
            os.path.dirname(files.state))
        self.assertEqual(asked[asked.index("--session-state") + 1],
                         files.state)
        # Queued turns are priced by the measurements the dashboard
        # refresh writes (F949).
        self.assertEqual(
            asked[asked.index("--cost-measurements") + 1],
            "~/.cache/dcfs-dashboard/cost_measurements.json")

    def test_a_turn_asks_admission_with_the_chains_of_the_live_seats(self):
        # Chain funding (Main 393) reads each coordinator's seat from the
        # live session files beside this one, at the check.
        files = self.role_environment("foreman-26.session.json")
        name = foreman_session.queue(files, "status of lane-3")
        foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        asked = self.asked()[-1]

        self.assertEqual(asked[asked.index("--chain-from") + 1],
                         os.path.dirname(files.state))

    def test_admission_and_completion_name_the_same_turn_reservation(self):
        files = self.role_environment()
        name = foreman_session.queue(files, "GATE: queued work")
        environ = dict(self.environ, DCFS_TURN_RESERVATION="turn-identity")
        self.assertIsNone(foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], environ, claims=[]))
        foreman_session.complete_reservation(environ)
        check, complete = self.asked()[-2:]
        self.assertEqual(check[check.index("--reservation-id") + 1],
                         "turn-identity")
        self.assertEqual(complete[0], "reservation-complete")
        self.assertEqual(complete[complete.index("--reservation-id") + 1],
                         "turn-identity")

    def test_an_opencode_turn_uses_the_producers_turn_cost_kind(self):
        files = self.role_environment()
        name = foreman_session.queue(files, "GATE: queued work")
        self.assertIsNone(foreman_session.admission_refusal(
            files, {"backend": "opencode", "model": "test/model"},
            [name], self.environ, claims=[]))
        asked = self.asked()[-1]
        self.assertEqual(asked[asked.index("--job-kind") + 1], "turn/cold")

    def queue_as(self, files, *sent):
        """Queues each (text, sender) of `sent`: the sender is what the
        sending session's own state names (None: no recorded sender)."""
        return [foreman_session.queue(files, text, sender=sender)
                for text, sender in sent]

    def test_a_class_1_senders_deciding_message_makes_the_turn_class_1(self):
        # Priority inheritance (Main, 2026-11-10, msg 272): Gray's GATE runs
        # as Gray in a class-3 coordinator's turn (Kleinrock's; Hamming is
        # class 1 since Main's ruling of 2026-11-10); Kleinrock keeps its own
        # class for messages that are not deciding or come from no better
        # class.
        # The sender is the one recorded when the message was queued (Main,
        # 2026-11-10, msg 302), never the one the text says.
        files = self.role_environment("foreman-23.session.json")
        gate = "[deciding] X: GATE for lane-3"
        for sent, want in (
                ([(gate, "gray")], "gray"),
                ([("Gray (durability): status of lane-3", "gray")],
                 "kleinrock"),
                ([(gate, "lamport")], "kleinrock"),
                ([(gate, "hopper")], "hopper"),
                ([(gate, "hopper"), (gate, "gray")], "gray"),
                ([(gate, "nobody")], "kleinrock"),
                ([(gate, None)], "kleinrock"),
                ([("[deciding] Gray (durability): GATE for lane-3", None)],
                 "kleinrock")):
            names = self.queue_as(files, *sent)

            self.assertEqual(
                foreman_session.turn_coordinator(files, names), want, sent)

    def test_the_heads_that_missed_inheritance_in_practice_now_inherit(self):
        # Main, 2026-11-10, msg 302: Ritchie's head has a parenthetical
        # after the name and Saltzer's names no sender at all. The turn is a
        # class-3 coordinator's (Kleinrock's), so a class-1 sender is better.
        files = self.role_environment("foreman-23.session.json")
        for head, sender in (
                ("[deciding] Ritchie (foreman-25) to Hamming: GATE: K2a "
                 "tip abc", "ritchie"),
                ("GATE: F800 btime, tip abc", "saltzer")):
            names = self.queue_as(files, (head, sender))

            self.assertEqual(
                foreman_session.turn_coordinator(files, names), sender, head)

    def test_the_sender_is_recorded_by_the_queue_not_written_in_the_text(
            self):
        files = self.role_environment()

        name = foreman_session.queue(files, "GATE: x", sender="saltzer")
        plain = foreman_session.queue(files, "GATE: y")

        self.assertEqual(foreman_session.recorded_sender(
            os.path.join(files.inbox, name)), "saltzer")
        self.assertIsNone(foreman_session.recorded_sender(
            os.path.join(files.inbox, plain)))
        with open(os.path.join(files.inbox, name), encoding="utf-8") as f:
            self.assertEqual(f.read(), "GATE: x")

    def test_a_send_records_the_sending_turn_and_job(self):
        sender_state = os.path.join(self.root, "foreman-14.session.json")
        files = self.role_environment()
        with unittest.mock.patch.object(foreman_session, "kick"), \
                unittest.mock.patch.object(liveness_scan, "after_event"):
            self.assertEqual(foreman_session.main(
                [files.state, "--", "F1 finished"],
                dict(self.environ, DCFS_DISPATCHER_STATE=sender_state,
                     DCFS_TURN_RESERVATION="turn-b", DCFS_JOB="run-7")), 0)
        [name] = fixture.inbox_names(files.state)

        self.assertEqual(foreman_session.turn_origins(files, [name]),
                         [{"sender": "church", "turn": "turn-b",
                           "job": "run-7"}])

    def test_a_message_without_a_sending_turn_has_no_origin_turn(self):
        files = self.role_environment()
        name = foreman_session.queue(files, "GATE: y")

        self.assertEqual(foreman_session.turn_origins(files, [name]),
                         [{"sender": None, "turn": None, "job": None}])

    def send_with(self, environ):
        """The recorded sender of "GATE: x" sent by main() to Hamming's
        inbox from a process with `environ` (the drainer and the scan are
        not started)."""
        files = self.role_environment()
        with unittest.mock.patch.object(foreman_session, "kick"), \
                unittest.mock.patch.object(liveness_scan, "after_event"):
            status = foreman_session.main(
                [files.state, "--", "GATE: x"], environ)
        self.assertEqual(status, 0)
        [name] = fixture.inbox_names(files.state)
        return foreman_session.recorded_sender(
            os.path.join(files.inbox, name))

    def test_a_send_from_a_session_records_that_sessions_coordinator(self):
        # The sending process's own state names the sender: Church's turn
        # sends with DCFS_DISPATCHER_STATE set to foreman-14's session file.
        sender_state = os.path.join(self.root, "foreman-14.session.json")

        self.assertEqual(self.send_with(
            dict(self.environ, DCFS_DISPATCHER_STATE=sender_state)),
            "church")

    def test_a_blocking_request_carries_inheritance_through_another_session(
            self):
        files = self.role_environment("foreman-23.session.json")
        [name] = self.queue_as(files, ("GATE: blocked Gray work", "gray"))
        foreman_session.write_durably(files.mark, name + "\n")

        origin = foreman_session.turn_coordinator(files, [name])
        sender = foreman_session.sender_of_environment(
            dict(self.environ, DCFS_DISPATCHER_STATE=files.state,
                 DCFS_COORDINATOR=origin))

        self.assertEqual(sender, "gray")

    def test_inheritance_survives_ack_before_a_turn_sends_its_next_gate(self):
        files = self.role_environment("foreman-23.session.json")
        names = self.queue_as(files, ("GATE: blocked Gray work", "gray"))
        foreman_session.write_durably(files.mark, names[0] + "\n")
        recipient = foreman_session.Files(
            os.path.join(self.root, "foreman-14.session.json"))
        observed = []

        def run(turn, prompt, session, on_read, feed=None, on_end=None):
            # Turn.run establishes this before starting the CLI; this fake
            # replaces that method, so it must supply the sending session too.
            turn.env["DCFS_DISPATCHER_STATE"] = turn.files.state
            on_read()
            self.assertFalse(os.path.exists(files.mark))
            self.assertEqual(fixture.inbox_names(files.state), [])
            sender = foreman_session.sender_of_environment(turn.env)
            forwarded = foreman_session.queue(recipient, "GATE: next blocker",
                                               sender=sender)
            observed.append(foreman_session.turn_coordinator(
                recipient, [forwarded]))
            result = foreman_session.Outcome()
            result.read = True
            return result

        with unittest.mock.patch.object(foreman_session.Turn, "run", run):
            read = foreman_session.run_batch(
                files, self.environ, {}, names, None, set(), set(), set(),
                claims=[])

        self.assertTrue(read)
        self.assertEqual(observed, ["gray"])

    def test_work_claims_survive_ack_and_the_next_blocking_hop(self):
        files = self.role_environment("foreman-23.session.json")
        recipient = self.role_environment("foreman-14.session.json")
        claims = [{"owner": "worker", "priority": 1, "pool": "worker-pool",
                   "points": 2, "expires_at": "2030-01-01T00:00:00Z"}]
        name = foreman_session.queue(files, "GATE: first blocker",
                                      sender="gray", claims=claims)
        foreman_session.write_durably(files.mark, name + "\n")
        observed = []

        def run(turn, prompt, session, on_read, feed=None, on_end=None):
            turn.env["DCFS_DISPATCHER_STATE"] = turn.files.state
            on_read()
            self.assertFalse(os.path.exists(files.mark))
            self.assertEqual(fixture.inbox_names(files.state), [])
            with unittest.mock.patch.object(foreman_session, "kick"):
                status = foreman_session.main(
                    [recipient.state, "--", "GATE: next blocker"], turn.env)
            self.assertEqual(status, 0)
            names = fixture.inbox_names(recipient.state)
            observed.extend(foreman_session.turn_claims(recipient, names))
            result = foreman_session.Outcome()
            result.read = True
            return result

        with unittest.mock.patch.object(foreman_session.Turn, "run", run):
            self.assertTrue(foreman_session.run_batch(
                files, self.environ, {}, [name], None, set(), set(), set(),
                claims=claims))
        self.assertEqual(observed, claims)

    def test_unrelated_or_text_only_messages_do_not_donate_work_claims(self):
        files = self.role_environment()
        claim = {"owner": "worker", "priority": 1, "pool": "other"}
        ordinary = foreman_session.queue(files, "status update", claims=[claim])
        text_only = foreman_session.queue(
            files, 'GATE: {"priority": 1, "owner": "worker"}')
        self.assertEqual(foreman_session.turn_claims(
            files, [ordinary, text_only]), [])

    def test_an_outage_claim_reaches_its_turn_from_any_message(self):
        # F998: outage work is exempt from the burn controls, and an outage
        # message needs no --deciding, which takes russ's yes each time.
        files = self.role_environment()
        outage = {"owner": "outage:F995", "priority": 1, "outage": "F995"}
        plain = {"owner": "worker", "priority": 1}
        name = foreman_session.queue(files, "fix the outage",
                                     claims=[outage, plain])
        self.assertEqual(foreman_session.turn_claims(files, [name]),
                         [outage])

    def test_a_coordinator_scoped_claim_reaches_the_launches_unretyped(self):
        # The claim is stamped once, on the message (tell.py --outage ROW
        # --outage-scope coordinator); the turn's environment carries it to
        # every run the turn starts, and a launch for an unrelated step keeps
        # it, with no claim typed on the launch.
        files = self.role_environment("foreman-23.session.json")
        outage = {"owner": "outage:F1107", "priority": 1,
                  "outage": "F1107", "scope": "coordinator"}
        name = foreman_session.queue(files, "fix the outage",
                                     claims=[outage])
        foreman_session.write_durably(files.mark, name + "\n")
        launched = []

        def run(turn, prompt, session, on_read, feed=None, on_end=None):
            on_read()
            launched.append(turn.env.get("DCFS_WORK_CLAIMS"))
            result = foreman_session.Outcome()
            result.read = True
            return result

        with unittest.mock.patch.object(foreman_session.Turn, "run", run):
            self.assertTrue(foreman_session.run_batch(
                files, self.environ, {}, [name], None, set(), set(), set(),
                claims=[outage]))
        self.assertEqual(len(launched), 1)
        for step in ("F972", "25.118"):
            with self.subTest(step=step):
                asked = foreman.admission_policy.run_work_claims(
                    step, None, launched[0])
                self.assertEqual(json.loads(asked), [outage])

    def send_claims(self, argv_claims, environ_claims):
        """The claims turn_claims reads off a message that main() queues to
        another coordinator from a turn whose environment holds
        `environ_claims` (a --work-claims flag when `argv_claims` is not
        None)."""
        recipient = self.role_environment("foreman-14.session.json")
        environ = dict(self.environ, DCFS_WORK_CLAIMS=json.dumps(
            environ_claims))
        flags = ([] if argv_claims is None
                 else ["--work-claims", json.dumps(argv_claims)])
        with unittest.mock.patch.object(foreman_session, "kick"), \
                unittest.mock.patch.object(liveness_scan, "after_event"):
            status = foreman_session.main(
                [*flags, recipient.state, "--", "status"], environ)
        self.assertEqual(status, 0)
        return foreman_session.turn_claims(
            recipient, fixture.inbox_names(recipient.state))

    def test_an_inherited_coordinator_scope_does_not_spread(self):
        # F1001: tell.py NAME MSG without --outage queues the claims of the
        # sender's own turn (DCFS_WORK_CLAIMS); a coordinator-scoped outage
        # claim must arrive row-scoped, or every run of every coordinator
        # its holder messages would be exempt from pacing.
        outage = {"owner": "outage:F1107", "priority": 1,
                  "outage": "F1107", "scope": "coordinator"}
        carried = self.send_claims(None, [outage])
        self.assertEqual(carried, [{"owner": "outage:F1107", "priority": 1,
                                    "outage": "F1107"}])
        asked = foreman.admission_policy.run_work_claims(
            "F972", None, json.dumps(carried))
        self.assertEqual(json.loads(asked), [])
        kept = foreman.admission_policy.run_work_claims(
            "F1107", None, json.dumps(carried))
        self.assertEqual(json.loads(kept), carried)

    def test_an_explicit_coordinator_scope_is_kept(self):
        outage = {"owner": "outage:F1107", "priority": 1,
                  "outage": "F1107", "scope": "coordinator"}
        self.assertEqual(self.send_claims([outage], []), [outage])

    def test_a_no_claim_turn_of_an_outage_owner_carries_its_outage_claim(self):
        # The row's leading owner token, Lamport, is the roster name of the
        # session's foreman; a turn whose messages donate no claim still
        # carries the owner's outage claim, read from the tip of main at
        # turn time.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", "Lamport (foreman-11)", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        name = foreman_session.queue(files, "status update")
        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]),
                             [{"owner": "outage:F1500", "priority": 1,
                               "outage": "F1500"}])

    def test_a_row_owned_by_another_foreman_carries_no_claim(self):
        # A row whose owner cell leads with another foreman's number
        # carries no claim for this session.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        rows = [("F1503", outage_fixture.row_tsv(
            "F1503", "foreman-2", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        name = foreman_session.queue(files, "status update")
        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]), [])

    def test_a_roster_name_in_the_owner_field_carries_the_claim(self):
        # Owners are written as names, not foreman numbers: the row owned by
        # "Dijkstra (containment)" is foreman-9's own when the roster names
        # Dijkstra as foreman-9, so the session's turn carries its claim.
        files = self.role_environment(
            "foreman-9.session.json",
            roster="| containment | Dijkstra (was foreman-9) |\n")
        rows = [("F1084", outage_fixture.row_tsv(
            "F1084", "Dijkstra (containment)", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        name = foreman_session.queue(files, "status update")
        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]),
                             [{"owner": "outage:F1084", "priority": 1,
                               "outage": "F1084"}])

    def test_a_row_owned_by_another_foremans_roster_name_carries_no_claim(
            self):
        # The roster names Dijkstra as foreman-9 and Hopper as foreman-5; a
        # row owned by Hopper is Hopper's, so Dijkstra's turn carries no
        # claim for it.
        files = self.role_environment(
            "foreman-9.session.json",
            roster=("| containment | Dijkstra (was foreman-9) |\n"
                    "| lands | Hopper (was foreman-5) |\n"))
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", "Hopper (lands)", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        name = foreman_session.queue(files, "status update")
        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]), [])

    def test_a_roster_name_that_is_a_near_miss_carries_no_claim(self):
        # The match is a whole token: "dijkstras" and "dijk" are not
        # "dijkstra", so neither owner names foreman-9's session.
        files = self.role_environment(
            "foreman-9.session.json",
            roster="| containment | Dijkstra (was foreman-9) |\n")
        name = foreman_session.queue(files, "status update")
        for owner in ("dijkstras", "dijk"):
            with self.subTest(owner=owner):
                rows = [("F1500", outage_fixture.row_tsv(
                    "F1500", owner, "OUTAGE: an outage", "open"))]
                tools = outage_fixture.rows_repo(
                    os.path.join(self.root, owner), rows)
                with unittest.mock.patch.object(
                        foreman_session.admission, "TOOLS", tools):
                    self.assertEqual(
                        foreman_session.turn_claims(files, [name]), [])

    def claims_of(self, owner, state, roster):
        """The claims `state`'s turn carries for an open OUTAGE row F1500
        whose owner cell is `owner`, under the roster table `roster`."""
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", owner, "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(
            os.path.join(self.root, "rows-" + state), rows)
        files = self.role_environment(state, roster=roster)
        name = foreman_session.queue(files, "status update")
        with unittest.mock.patch.object(
                foreman_session.admission, "TOOLS", tools):
            return foreman_session.turn_claims(files, [name])

    OWNED = [{"owner": "outage:F1500", "priority": 1, "outage": "F1500"}]
    OWNER_ROSTER = "\n".join((
        "| delivery | Lamport (foreman-11) |",
        "| tooling | Hopper (foreman-5) |",
        "| owner | Erlang (foreman-20) |",
        "| failure | Toueg (foreman-22) |",
        "| containment | Dijkstra (foreman-9) |")) + "\n"

    def test_an_owner_cell_names_its_leading_token_only(self):
        # The owner is the cell's leading token: a name resolves through
        # the roster to its foreman number, a foreman-N is that session.
        # Whatever follows the leading token (a filer, a sub-foreman's
        # parent, a former number) owns nothing.
        for owner, state, want in (
                ("Lamport (delivery); filed by Erlang (foreman-20)",
                 "foreman-11.session.json", self.OWNED),
                ("Lamport (delivery); filed by Erlang (foreman-20)",
                 "foreman-20.session.json", []),
                ("Toueg (foreman-22; sub-foreman of Hopper (foreman-5))",
                 "foreman-22.session.json", self.OWNED),
                ("Toueg (foreman-22; sub-foreman of Hopper (foreman-5))",
                 "foreman-5.session.json", []),
                ("Hopper (was foreman-11)",
                 "foreman-11.session.json", []),
                ("Hopper (was foreman-11)",
                 "foreman-5.session.json", self.OWNED),
                ("Dijkstra (containment)",
                 "foreman-9.session.json", self.OWNED),
                ("foreman-9, lane-3", "foreman-9.session.json", self.OWNED),
                ("foreman-9, lane-3", "foreman-5.session.json", []),
                ("orchestrator", "foreman-11.session.json", []),
                ("product backlog (a, foreman-11)",
                 "foreman-11.session.json", [])):
            with self.subTest(owner=owner, state=state):
                self.assertEqual(
                    self.claims_of(owner, state, self.OWNER_ROSTER), want)

    def test_a_roster_that_cannot_be_read_falls_back_to_the_foreman_number(
            self):
        # A roster that cannot be read names no foreman, so the match is the
        # foreman number alone: the row owned by "foreman-9" still claims,
        # the row owned by "Dijkstra (containment)" does not, and the turn
        # raises nothing.
        files = self.role_environment("foreman-9.session.json")
        rows = [("F1084", outage_fixture.row_tsv(
            "F1084", "foreman-9", "OUTAGE: an outage", "open")),
                ("F1500", outage_fixture.row_tsv(
                    "F1500", "Dijkstra (containment)", "OUTAGE: an outage",
                    "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        name = foreman_session.queue(files, "status update")
        with unittest.mock.patch.object(
                foreman_session, "DEFAULT_EFFORTS",
                os.path.join(self.root, "no-roster.md")), \
                unittest.mock.patch.object(foreman_session.admission,
                                           "TOOLS", tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]),
                             [{"owner": "outage:F1084", "priority": 1,
                               "outage": "F1084"}])

    def test_the_owner_match_is_a_whole_token_not_a_substring(self):
        # The owner cell's leading token is foreman-11. foreman-1 and
        # foreman-110 are near misses that share a prefix with it, and only
        # foreman-11's turn carries the claim: the match is a whole token,
        # never a substring.
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", "foreman-11", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        for state, want in (
                ("foreman-1.session.json", []),
                ("foreman-110.session.json", []),
                ("foreman-11.session.json",
                 [{"owner": "outage:F1500", "priority": 1,
                   "outage": "F1500"}])):
            with self.subTest(state=state):
                files = self.role_environment(
                    state, roster=self.OWNER_ROSTER)
                name = foreman_session.queue(files, "status update")
                with unittest.mock.patch.object(
                        foreman_session.admission, "TOOLS", tools):
                    self.assertEqual(
                        foreman_session.turn_claims(files, [name]), want)

    def test_a_donated_outage_claim_is_not_doubled_by_the_owner(self):
        # A message that already donated the owner's outage claim does not
        # carry it twice.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", "Lamport (foreman-11)", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        outage = {"owner": "outage:F1500", "priority": 1, "outage": "F1500"}
        name = foreman_session.queue(files, "fix the outage", claims=[outage])
        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]),
                             [outage])

    def test_unreadable_rows_carry_no_claim_and_raise_nothing(self):
        # Rows that cannot be read (git cannot run) carry no claim and raise
        # nothing: the turn fails closed.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", "Lamport (foreman-11)", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        name = foreman_session.queue(files, "status update")
        # git cannot run at all: subprocess.run raises an OSError, which
        # owner_outage_claims catches, so no row carries a claim.
        with unittest.mock.patch.object(subprocess, "run",
                                        side_effect=FileNotFoundError), \
                unittest.mock.patch.object(foreman_session.admission,
                                           "TOOLS", tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]), [])

    def test_rows_of_a_directory_that_is_no_repository_carry_no_claim(self):
        # The tools can sit outside any repository (Bazel's runfiles), where
        # outage_rows answers None: the owner carries no claim and nothing
        # raises -- the turn fails closed.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        tools = os.path.join(self.root, "runfiles", "tools", "agents")
        os.makedirs(tools)
        name = foreman_session.queue(files, "status update")
        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]), [])

    def test_an_uppercase_owner_names_the_foreman_too(self):
        # The owner cell's leading token is lower-cased before the match, so
        # an owner written FOREMAN-11 or LAMPORT claims for foreman-11.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        name = foreman_session.queue(files, "status update")
        for owner in ("FOREMAN-11", "LAMPORT (delivery)"):
            with self.subTest(owner=owner):
                rows = [("F1500", outage_fixture.row_tsv(
                    "F1500", owner, "OUTAGE: an outage", "open"))]
                tools = outage_fixture.rows_repo(
                    os.path.join(self.root, "rows-" + owner[:3]), rows)
                with unittest.mock.patch.object(
                        foreman_session.admission, "TOOLS", tools):
                    self.assertEqual(
                        foreman_session.turn_claims(files, [name]),
                        self.OWNED)

    def test_a_state_that_names_no_foreman_carries_no_owner_claim(self):
        # A session whose state file is not named
        # foreman-N.session.json names no foreman, so no row is its own: no
        # owner claim, whatever main holds.
        files = self.role_environment("the-session.json")
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", "Lamport (foreman-11)", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        name = foreman_session.queue(files, "status update")
        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools):
            self.assertEqual(foreman_session.turn_claims(files, [name]), [])

    def test_a_turn_of_no_message_carries_the_owner_claims(self):
        # A turn whose batch is empty (names=[]) still carries the owner's
        # outage claims: the claims are the turn's admission input, not a
        # property of its messages.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", "Lamport (foreman-11)", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools):
            self.assertEqual(foreman_session.turn_claims(files, []),
                             [{"owner": "outage:F1500", "priority": 1,
                               "outage": "F1500"}])

    def test_the_owner_rows_are_read_in_a_constant_number_of_git_calls(self):
        # One git grep reads the owner's rows at the tip of main. The call
        # count stays constant as the number of rows grows.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        name = foreman_session.queue(files, "status update")
        counts = {}
        for rows in (3, 30):
            with self.subTest(rows=rows):
                lines = [
                    ("F15%02d" % n, outage_fixture.row_tsv(
                        "F15%02d" % n, "Lamport (foreman-11)",
                        "OUTAGE: an outage", "open"))
                    for n in range(rows)
                ]
                tools = outage_fixture.rows_repo(
                    os.path.join(self.root, "rows%d" % rows), lines)
                calls = []
                with unittest.mock.patch.object(
                        foreman_session.admission, "TOOLS", tools), \
                        unittest.mock.patch.object(
                            subprocess, "run",
                            outage_fixture.counting_run(calls)):
                    claims = foreman_session.turn_claims(files, [name])
                counts[rows] = len([c for c in calls if c[0] == "git"])
                self.assertEqual(len(claims), rows)
        self.assertEqual(counts, {3: 1, 30: 1})

    def test_a_drained_turn_reads_the_owner_claims_once(self):
        # A drained turn reads the owner's outage claims of main once. The
        # admission ask and the environment of the runs it starts share that
        # one result instead of scanning the rows separately.
        files = self.role_environment("foreman-11.session.json",
                                      roster=self.OWNER_ROSTER)
        rows = [("F1500", outage_fixture.row_tsv(
            "F1500", "Lamport (foreman-11)", "OUTAGE: an outage", "open"))]
        tools = outage_fixture.rows_repo(self.root, rows)
        name = foreman_session.queue(files, "status update")
        calls = []

        def run(turn, prompt, session, on_read, feed=None, on_end=None):
            self.assertEqual(
                json.loads(turn.env["DCFS_WORK_CLAIMS"]),
                [{"owner": "outage:F1500", "priority": 1,
                  "outage": "F1500"}])
            on_read()
            result = foreman_session.Outcome()
            result.read = True
            return result

        with unittest.mock.patch.object(foreman_session.admission, "TOOLS",
                                        tools), \
                unittest.mock.patch.object(foreman_session.Turn, "run",
                                           run), \
                unittest.mock.patch.object(
                    subprocess, "run", outage_fixture.counting_run(calls)):
            foreman_session.drain_held(files, self.environ, {}, set(), set())

        self.assertEqual(len([c for c in calls if c[0] == "git"]), 1)
        # asked()[0] is the check; the last is the reservation's completion.
        asked = self.asked()[0]
        self.assertEqual(
            json.loads(asked[asked.index("--work-claims") + 1]),
            [{"owner": "outage:F1500", "priority": 1, "outage": "F1500"}])

    def test_a_turns_age_is_its_oldest_message_not_its_last_deferral(self):
        files = self.role_environment("foreman-23.session.json")
        names = self.queue_as(files, ("watch queued work", None))
        queued_at = 1_700_000_000
        os.utime(os.path.join(files.inbox, names[0]), (queued_at, queued_at))

        foreman_session.admission_refusal(
            files, {"backend": "claude"}, names, self.environ, claims=[])

        asked = self.asked()[-1]
        self.assertIn("--queued-at", asked)
        stamp = asked[asked.index("--queued-at") + 1]
        parsed = datetime.datetime.fromisoformat(stamp.replace("Z", "+00:00"))
        self.assertEqual(parsed.timestamp(), queued_at)

    def test_a_send_from_outside_a_coordinator_records_no_sender(self):
        environ = {k: v for k, v in self.environ.items()
                   if k != "DCFS_DISPATCHER_STATE"}

        self.assertIsNone(self.send_with(environ))

    def test_a_state_the_roster_cannot_name_records_no_sender(self):
        state = os.path.join(self.root, "x.json")

        self.assertIsNone(self.send_with(
            dict(self.environ, DCFS_DISPATCHER_STATE=state)))

    def test_only_an_unsupported_attribute_is_recorded_silently(self):
        files = self.role_environment()
        for code, noted in ((errno.ENOTSUP, False), (errno.EACCES, True)):
            err = io.StringIO()
            with unittest.mock.patch.object(
                    foreman_session.os, "setxattr",
                    side_effect=OSError(code, "no")), \
                    unittest.mock.patch.object(foreman_session.sys, "stderr",
                                               err):
                name = foreman_session.queue(files, "GATE: x", sender="gray")

            self.assertIsNone(foreman_session.recorded_sender(
                os.path.join(files.inbox, name)))
            self.assertEqual("sender 'gray' not recorded" in err.getvalue(),
                             noted, code)

    def test_every_attribute_is_recorded_silently_only_when_unsupported(self):
        files = self.role_environment()
        claims = [{"owner": "worker", "priority": 1, "pool": "worker-pool"}]
        origin = {"DCFS_TURN_RESERVATION": "turn-1", "DCFS_JOB": "job-1"}
        for code, noted in ((errno.ENOTSUP, False), (errno.EACCES, True)):
            err = io.StringIO()
            with unittest.mock.patch.object(
                    foreman_session.os, "setxattr",
                    side_effect=OSError(code, "no")), \
                    unittest.mock.patch.object(foreman_session.sys, "stderr",
                                               err):
                foreman_session.queue(files, "GATE: x", sender="gray",
                                      claims=claims, origin=origin)

            for what in ("sender", "DCFS_TURN_RESERVATION", "DCFS_JOB",
                         "work claims"):
                self.assertEqual(what in err.getvalue(), noted, (code, what))

    def test_the_admission_ask_names_the_inherited_coordinator(self):
        files = self.role_environment("foreman-23.session.json")
        names = self.queue_as(
            files, ("[deciding] Gray (durability): GATE for lane-3", "gray"))

        foreman_session.admission_refusal(
            files, {"backend": "claude"}, names, self.environ, claims=[])

        asked = self.asked()[-1]
        self.assertEqual(asked[asked.index("--coordinator") + 1], "gray")

    def test_a_coordinator_the_roster_cannot_name_asks_as_unknown(self):
        files = self.role_environment("hamming.json")
        name = foreman_session.queue(files, "status of lane-3")

        foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        asked = self.asked()[0]
        self.assertEqual(asked[asked.index("--coordinator") + 1], "unknown")

    def test_a_second_deferral_keeps_the_time_of_the_first(self):
        files = foreman_session.Files(os.path.join(self.root, "d.json"))
        with unittest.mock.patch.object(foreman_session.time, "time",
                                        return_value=1000.0):
            foreman_session.defer(files, "first", set(), set(), set())
        with unittest.mock.patch.object(foreman_session.time, "time",
                                        return_value=5000.0):
            foreman_session.defer(files, "second", set(), set(), set())

        with open(files.deferred, encoding="utf-8") as f:
            deferred = json.load(f)

        self.assertEqual(deferred["reason"], "second")
        self.assertEqual(deferred["at"], 5000.0)
        self.assertEqual(deferred["since"], 1000.0)

    def test_a_deferral_after_an_admitted_turn_starts_a_new_since(self):
        files = foreman_session.Files(os.path.join(self.root, "d.json"))
        with unittest.mock.patch.object(foreman_session.time, "time",
                                        return_value=1000.0):
            foreman_session.defer(files, "first", set(), set(), set())
        os.unlink(files.deferred)
        with unittest.mock.patch.object(foreman_session.time, "time",
                                        return_value=5000.0):
            foreman_session.defer(files, "again", set(), set(), set())

        with open(files.deferred, encoding="utf-8") as f:
            self.assertEqual(json.load(f)["since"], 5000.0)

    def test_a_state_file_with_no_foreman_number_is_not_deciding_by_role(
            self):
        files = self.role_environment("hamming.json")
        name = foreman_session.queue(files, "status of lane-3")

        foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        self.assertNotIn("--deciding", self.asked()[0])

    def test_an_unreadable_roles_table_is_not_deciding_by_role(self):
        files = self.role_environment()
        os.unlink(foreman_session.DEFAULT_ROLES)
        name = foreman_session.queue(files, "status of lane-3")

        foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

        self.assertNotIn("--deciding", self.asked()[0])

    def test_the_real_roster_and_roles_find_hamming_deciding(self):
        # The shipped files, not fixtures: a roster with no row for Hamming
        # made the role a no-op in production.
        self.assertTrue(foreman_session.deciding_by_role(
            "foreman-26.session.json"))
        self.assertFalse(foreman_session.deciding_by_role(
            "foreman-14.session.json"))

    def test_a_missing_roster_is_not_deciding_by_role(self):
        files = self.role_environment()
        os.unlink(foreman_session.DEFAULT_EFFORTS)

        self.assertFalse(foreman_session.deciding_by_role(files.state))

    def test_an_unreadable_roster_is_not_deciding_by_role(self):
        files = self.role_environment()
        with open(foreman_session.DEFAULT_EFFORTS, "wb") as f:
            f.write(b"\xff\xfe not utf-8 \xff")

        self.assertFalse(foreman_session.deciding_by_role(files.state))

    def test_a_roles_table_that_does_not_parse_is_not_deciding_by_role(self):
        files = self.role_environment()
        with open(foreman_session.DEFAULT_ROLES, "w", encoding="utf-8") as f:
            f.write("deciding = [\n")

        self.assertFalse(foreman_session.deciding_by_role(files.state))

    def test_a_roles_table_that_is_not_utf8_is_not_deciding_by_role(self):
        files = self.role_environment()
        with open(foreman_session.DEFAULT_ROLES, "wb") as f:
            f.write(b'deciding = ["\xff\xfe"]\n')

        self.assertFalse(foreman_session.deciding_by_role(files.state))

    def test_a_roles_entry_that_is_not_a_string_does_not_raise(self):
        files = self.role_environment()
        with open(foreman_session.DEFAULT_ROLES, "w", encoding="utf-8") as f:
            f.write('deciding = [1]\n')

        self.assertFalse(foreman_session.deciding_by_role(files.state))

    def lease(self, files, age_s):
        with open(files.state + ".lease", "w", encoding="utf-8") as f:
            json.dump({"since": time.time() - age_s}, f)

    def ask(self, files):
        name = foreman_session.queue(files, "status of lane-3")
        return foreman_session.admission_refusal(
            files, {"backend": "claude"}, [name], self.environ, claims=[])

    def test_a_turn_with_no_lease_is_asked_cold_and_starts_a_lease(self):
        state, _ = self.coordinator()
        files = foreman_session.Files(state)

        self.assertIsNone(self.ask(files))

        self.assertEqual(self.asked()[0][-2:], ["--turn", "cold"])
        with open(files.state + ".lease", encoding="utf-8") as f:
            self.assertAlmostEqual(json.load(f)["since"], time.time(), delta=60)

    def test_a_turn_inside_the_lease_is_asked_warm_and_keeps_it(self):
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        self.lease(files, 600)
        with open(files.state + ".lease", encoding="utf-8") as f:
            before = f.read()

        self.assertIsNone(self.ask(files))

        self.assertEqual(self.asked()[0][-2:], ["--turn", "warm"])
        with open(files.state + ".lease", encoding="utf-8") as f:
            self.assertEqual(f.read(), before)

    def test_a_turn_after_the_lease_is_cold_and_starts_a_new_one(self):
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        self.lease(files, foreman_session.LEASE_SECONDS + 60)

        self.assertIsNone(self.ask(files))

        self.assertEqual(self.asked()[0][-2:], ["--turn", "cold"])
        with open(files.state + ".lease", encoding="utf-8") as f:
            self.assertAlmostEqual(json.load(f)["since"], time.time(), delta=60)

    def test_a_coordinator_that_is_not_claude_is_never_asked_warm(self):
        # The lease rests on Anthropic's one-hour cache, measured on Claude
        # transcripts only.
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        self.lease(files, 600)
        name = foreman_session.queue(files, "status of lane-3")

        why = foreman_session.admission_refusal(
            files, {"backend": "agy", "model": "gemini-3"}, [name],
            self.environ, claims=[])

        self.assertIsNone(why)
        self.assertNotIn("--turn", self.asked()[0])
        with open(files.state + ".lease", encoding="utf-8") as f:
            self.assertLess(time.time() - json.load(f)["since"], 700)

    def test_a_refused_turn_starts_no_lease(self):
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        self.refuse()

        self.assertIsNotNone(self.ask(files))

        self.assertFalse(os.path.exists(files.state + ".lease"))

    def test_the_lease_is_shorter_than_the_one_hour_cache(self):
        self.assertLess(foreman_session.LEASE_SECONDS, 3600)
        self.assertGreater(foreman_session.LEASE_SECONDS, 1800)

    def test_a_plain_message_does_not_ask_as_deciding(self):
        state, fake = self.coordinator()

        self.send(state, fake, "m1")
        fixture.wait_drained(state)

        self.assertNotIn("--deciding", self.asked()[0])

    def test_an_answer_that_is_not_admitted_defers_the_batch(self):
        state, fake = self.coordinator()
        self.refuse("silent")

        self.send(state, fake, "m1")
        fixture.wait_drained(state)

        self.assertEqual(fixture.calls(fake), [])
        with open(state + ".deferred", encoding="utf-8") as f:
            self.assertIn("no answer", json.load(f)["reason"])

    def test_a_drainer_stops_when_its_session_turns_interactive(self):
        state, fake = self.coordinator()
        fixture.hold_next_turn(fake)
        first = self.start_send(state, fake, "m1")
        fixture.wait_held(self, fake)
        self.set_mode(state, "interactive")
        # F1299: m2 is queued for the live session's hooks, and the drainer,
        # which stops at the mark, gives it no turn.
        second = self.send(state, fake, "m2")
        self.assertEqual((second.returncode, second.stderr), (0, ""))
        fixture.release_turn(fake)
        self.assertEqual(first.wait(), 0)
        fixture.wait_drained(state)

        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])
        self.assertNotIn("m2", turn["text"])
        self.assertEqual(fixture.inbox_texts(state), ["m2"])

    def test_a_mark_removed_as_the_drainer_releases_is_not_missed(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "m1")
        self.set_mode(state, "interactive")
        lock = foreman_session.try_lock(files)
        bins = {"opencode": fake, "claude": fake, "agy": fake}
        real = foreman_session.interactive

        def interactive(files):
            # The mark is removed just after the drainer has seen it.
            seen = real(files)
            if seen:
                self.set_mode(state, None)
            return seen

        with unittest.mock.patch.object(
                foreman_session, "interactive", interactive):
            self.drain(files, lock, bins)

        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])

    def test_a_drainer_started_by_a_suppressed_send_still_scans(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        lock = foreman_session.try_lock(files)
        environ = dict(self.environ, **{liveness_scan.SUPPRESS: "1"})
        bins = {"opencode": fake, "claude": fake, "agy": fake}
        with unittest.mock.patch.object(
                foreman_session.subprocess, "Popen") as popen:
            foreman_session.start_drainer(files, lock, environ, bins)
        self.assertNotIn(liveness_scan.SUPPRESS, popen.call_args.kwargs["env"])
        self.assertEqual("1", environ[liveness_scan.SUPPRESS])

    def test_a_drainer_does_not_inherit_its_senders_turn_or_job(self):
        # Hamming 401: a --deciding send from a run's end carries DCFS_JOB;
        # every turn the drainer later runs would record that job on its
        # messages, a false read for admission_chain.tokens_per_job.
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        lock = foreman_session.try_lock(files)
        self.addCleanup(os.close, lock)
        environ = dict(self.environ, DCFS_JOB="run-1",
                       DCFS_TURN_RESERVATION="turn-1",
                       DCFS_TURN_ORIGINS="[]")
        with unittest.mock.patch.object(
                foreman_session.subprocess, "Popen") as popen:
            foreman_session.start_drainer(files, lock, environ, self.BINS)
        env = popen.call_args.kwargs["env"]
        self.assertEqual([key for key in ("DCFS_JOB", "DCFS_TURN_RESERVATION",
                                          "DCFS_TURN_ORIGINS") if key in env],
                         [])

    def lane_script(self, modules=False):
        """A main checkout holding the drainer file and a lane copy of it;
        returns (main file, lane file). With `modules`, both hold the real
        drainer file and the modules it imports, to run."""
        temp = tempfile.TemporaryDirectory(dir=self.root)
        self.addCleanup(temp.cleanup)
        root = temp.name
        real = foreman_session.__file__
        main = os.path.join(root, "tools", "agents", "foreman_session.py")
        lane = os.path.join(root, "lanes", "lane-3", "tools", "agents",
                            "foreman_session.py")
        for path in (main, lane):
            os.makedirs(os.path.dirname(path))
            for module in (liveness_scan.imported_modules(real) if modules
                           else [real]):
                shutil.copy(module, os.path.join(
                    os.path.dirname(path), os.path.basename(module)))
        return main, lane

    def test_main_script_is_the_main_checkouts_file(self):
        main, lane = self.lane_script()
        self.assertEqual(foreman_session.main_script(lane), main)
        self.assertEqual(foreman_session.main_script(main), main)
        gone = lane.replace("/agents/", "/other/")
        self.assertEqual(foreman_session.main_script(gone), gone)

    def test_main_copy_takes_the_innermost_lane(self):
        # A tree under a lane (a test's, or a gate checkout's) holds its own.
        root = tempfile.TemporaryDirectory(dir=self.root)
        self.addCleanup(root.cleanup)
        outer = os.path.join(root.name, "lanes", "lane-9")
        inner = os.path.join(outer, "lanes", "lane-3", "tools", "agents",
                             "foreman_session.py")
        self.assertEqual(
            liveness_scan.main_copy(inner),
            os.path.join(outer, "tools", "agents", "foreman_session.py"))

    def test_main_copy_leaves_a_bare_lane_directory_alone(self):
        root = tempfile.TemporaryDirectory(dir=self.root)
        self.addCleanup(root.cleanup)
        bare = os.path.realpath(os.path.join(root.name, "lanes", "lane-3"))
        self.assertEqual(liveness_scan.main_copy(bare), bare)

    def test_main_script_is_main_through_a_symlinked_checkout(self):
        main, _ = self.lane_script()
        link = os.path.join(self.root, "link")
        os.symlink(os.path.dirname(os.path.dirname(os.path.dirname(main))),
                   link)
        through = os.path.join(link, "lanes", "lane-3", "tools", "agents",
                               "foreman_session.py")
        self.assertEqual(foreman_session.main_script(through),
                         os.path.realpath(main))

    BINS = {"opencode": "oc", "claude": "cl", "agy": "ag"}

    def argv(self, script, state, lock):
        return [sys.executable, "-I", script, state, "--drain-fd",
                str(lock), "--opencode-bin", "oc", "--claude-bin", "cl",
                "--agy-bin", "ag"]

    def test_a_drainer_is_started_from_the_main_checkouts_file(self):
        state, _ = self.coordinator()
        files = foreman_session.Files(state)
        lock = foreman_session.try_lock(files)
        self.addCleanup(os.close, lock)
        main, lane = self.lane_script()
        with unittest.mock.patch.object(foreman_session, "SCRIPT", lane), \
                unittest.mock.patch.object(
                    foreman_session.subprocess, "Popen") as popen:
            foreman_session.start_drainer(
                files, lock, self.environ, self.BINS)
        self.assertEqual(popen.call_args.args[0],
                         self.argv(main, state, lock))

    def test_a_drainer_reloads_main_code_before_its_first_turn(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "m1")
        lock = foreman_session.try_lock(files)
        self.addCleanup(os.close, lock)
        main, lane = self.lane_script()

        class Reloaded(Exception):
            pass

        def execv(path, argv):
            raise Reloaded(path, argv)

        with unittest.mock.patch.object(foreman_session, "SCRIPT", lane), \
                unittest.mock.patch.object(
                    foreman_session.os, "execv", execv), \
                contextlib.redirect_stderr(io.StringIO()) as log, \
                self.assertRaises(Reloaded) as reloaded:
            foreman_session.drain(files, lock, self.environ, self.BINS)
        path, argv = reloaded.exception.args
        self.assertEqual(path, sys.executable)
        self.assertEqual(argv, self.argv(main, state, lock))
        self.assertTrue(os.get_inheritable(lock))
        # It reloads before it reads: the message is for the new code.
        self.assertEqual(fixture.calls(fake), [])
        self.assertIn(f"reload: {lane} -> {main}", log.getvalue())

    def test_a_lane_drainer_execs_into_main_and_keeps_its_lock(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "m1")
        fixture.hold_next_turn(fake)
        main, lane = self.lane_script(modules=True)
        bins = {"opencode": fake, "claude": fake, "agy": fake}
        lock = foreman_session.try_lock(files)
        drainer = subprocess.Popen(
            foreman_session.drainer_argv(lane, files, lock, bins),
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, pass_fds=(lock,), env=self.environ,
            text=True)
        os.close(lock)
        self.addCleanup(drainer.stdout.close)
        self.addCleanup(drainer.wait)
        self.addCleanup(fixture.unblock, fake)
        # The held turn is the new code's: it started after the exec.
        fixture.wait_held(self, fake)
        with open(f"/proc/{drainer.pid}/cmdline", "rb") as f:
            cmdline = f.read().decode().split("\0")
        self.assertEqual(cmdline[2], main)
        self.assertIsNone(foreman_session.try_lock(files))
        fixture.release_turn(fake)
        self.assertEqual(drainer.wait(), 0)
        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])
        self.assertIn(f"reload: {lane} -> {main}", drainer.stdout.read())

    def test_a_drainer_on_main_code_does_not_reload(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "m1")
        lock = foreman_session.try_lock(files)
        bins = {"opencode": fake, "claude": fake, "agy": fake}
        main, _ = self.lane_script()
        code = liveness_scan.code_identity(main)
        with unittest.mock.patch.object(foreman_session, "SCRIPT", main), \
                unittest.mock.patch.object(foreman_session, "CODE", code), \
                unittest.mock.patch.object(
                    foreman_session.os, "execv") as execv:
            self.drain(files, lock, bins)
        execv.assert_not_called()
        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])

    def test_a_drainer_on_main_code_reloads_when_main_changed(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "m1")
        lock = foreman_session.try_lock(files)
        self.addCleanup(os.close, lock)
        main, _ = self.lane_script()

        class Reloaded(Exception):
            pass

        def execv(path, argv):
            raise Reloaded(argv)

        with unittest.mock.patch.object(foreman_session, "SCRIPT", main), \
                unittest.mock.patch.object(foreman_session, "CODE", "old"), \
                unittest.mock.patch.object(
                    foreman_session.os, "execv", execv), \
                contextlib.redirect_stderr(io.StringIO()) as log, \
                self.assertRaises(Reloaded) as reloaded:
            foreman_session.drain(files, lock, self.environ, self.BINS)
        self.assertEqual(reloaded.exception.args[0][2], main)
        self.assertEqual(fixture.calls(fake), [])
        new = liveness_scan.code_identity(main)
        self.assertIn(f"reload: code old -> {new}", log.getvalue())

    def test_a_drainer_logs_the_code_it_runs(self):
        state, fake = self.coordinator()
        files = foreman_session.Files(state)
        foreman_session.queue(files, "m1")
        lock = foreman_session.try_lock(files)
        bins = {"opencode": fake, "claude": fake, "agy": fake}
        with contextlib.redirect_stderr(io.StringIO()) as log:
            self.drain(files, lock, bins)
        self.assertIn(
            f"code: {foreman_session.CODE} {os.getpid()} "
            f"{foreman_session.SCRIPT}",
            log.getvalue())

    def test_a_send_scans_after_it_queued_its_message(self):
        state, fake = self.coordinator()
        seen = []

        def after_event(cache_dir, environ):
            seen.append((cache_dir, environ, fixture.inbox_names(state)))

        with unittest.mock.patch.object(
                liveness_scan, "after_event", after_event), \
                unittest.mock.patch.object(foreman_session, "kick"):
            status = foreman_session.main(
                [state, "m1", "--claude-bin", fake], self.environ)

        self.assertEqual(status, 0)
        [(cache_dir, environ, names)] = seen
        self.assertEqual(cache_dir, self.root)
        self.assertIs(environ, self.environ)
        self.assertEqual(len(names), 1)

    def test_a_drainer_scans_after_each_batch(self):
        state, fake = self.coordinator()
        with unittest.mock.patch.object(foreman_session, "kick"):
            self.assertEqual(foreman_session.main(
                [state, "m1", "--claude-bin", fake], self.environ), 0)
        files = foreman_session.Files(state)
        lock = foreman_session.try_lock(files)
        bins = {"opencode": fake, "claude": fake, "agy": fake}
        seen = []

        def after_event(cache_dir, environ):
            seen.append((cache_dir, len(fixture.calls(fake)),
                         fixture.inbox_names(state)))

        with unittest.mock.patch.object(
                liveness_scan, "after_event", after_event):
            self.drain(files, lock, bins)

        self.assertEqual(seen, [(self.root, 1, [])])

    def test_a_workers_ai_coordinator_is_refused(self):
        # Its turns never read the neuron meter (foreman.py does, per job).
        state = os.path.join(self.root, "cf.json")

        done = subprocess.run(
            fixture.session_argv(
                state, os.path.join(self.root, "none"), "hi", "--lane",
                self.lane, "--model",
                "cloudflare-workers-ai/@cf/zai-org/glm-4.7-flash",
                "--backend", "opencode"),
            env=self.environ, capture_output=True, text=True,
            timeout=fixture.HANG_GUARD_SECONDS)

        self.assertNotEqual(done.returncode, 0)
        self.assertIn("Workers AI", done.stderr)
        self.assertFalse(os.path.exists(state))

    def test_a_send_to_an_idle_recipient_starts_a_detached_turn(self):
        state, fake = self.coordinator()
        done = self.send(state, fake, "m1")
        self.assertEqual(done.returncode, 0, done.stderr)
        fixture.wait_drained(state)
        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])
        # The drainer is a session of its own (start_new_session), so the
        # turn is no process of the caller's session.
        self.assertNotEqual(turn["sid"], os.getsid(0))
        self.assertEqual(fixture.inbox_names(state), [])

    def test_the_cli_holds_the_turn_lock_and_dies_with_its_drainer(self):
        state, fake = self.coordinator()
        fixture.set_mode(fake, "kill")
        fixture.hold_next_turn(fake)
        os.mkfifo(fake + ".never")
        self.start_send(state, fake, "m1")
        pid = fixture.wait_held(self, fake)
        # The CLI, not the drainer, holds the turn lock: a POSIX record
        # lock, which F_GETLK reports with its owner (man 2 fcntl).
        fd = os.open(state + ".turn", os.O_RDWR | os.O_CREAT, 0o600)
        self.addCleanup(os.close, fd)
        # struct flock of x86-64: l_type, l_whence, l_start, l_len, l_pid.
        query = struct.pack("hhqqi4x", fcntl.F_WRLCK, os.SEEK_SET, 0, 0, 0)
        holder = struct.unpack("hhqqi4x",
                               fcntl.fcntl(fd, fcntl.F_GETLK, query))
        self.assertEqual((holder[0], holder[4]), (fcntl.F_WRLCK, pid))
        # The fake kills its drainer before the read: PR_SET_PDEATHSIG kills
        # the fake, which frees the turn lock.
        fixture.release_turn(fake)
        self.lock_turn(state).close()
        # Nothing acked the message, and its name is the counter's first.
        self.assertEqual(fixture.inbox_names(state), ["0" * 19 + "1"])
        # A call with no message is a sweep: it starts the next drainer,
        # whose turn reads the message again, as one that may repeat.
        fixture.set_mode(fake, "ok")
        self.assertEqual(self.send(state, fake).returncode, 0)
        fixture.wait_drained(state)
        self.assertEqual(self.blocks(fixture.calls(fake)[-1]["text"]),
                         [(f"message 1 {MAY_REPEAT}:", "m1")])
        self.assertEqual(fixture.inbox_names(state), [])

    def test_no_turn_starts_while_an_older_cli_holds_the_turn_lock(self):
        state, fake = self.coordinator()
        # The test plays an orphan CLI whose kill has not landed yet.
        orphan = self.lock_turn(state)
        self.assertEqual(self.send(state, fake, "m1").returncode, 0)
        self.assertEqual(fixture.calls(fake), [])
        orphan.close()
        fixture.wait_drained(state)
        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])

    def test_pending_notices_are_read_first_and_again_after_a_crash(self):
        state, fake = self.coordinator()
        pending = state + ".pending.jsonl"
        wake_orchestrator.write_pending(pending, ["A finished", "B finished"])
        fixture.set_mode(fake, "kill")
        fixture.hold_next_turn(fake)
        os.mkfifo(fake + ".never")
        self.start_send(state, fake, "C finished")
        fixture.wait_held(self, fake)
        fixture.release_turn(fake)
        self.lock_turn(state).close()
        # The drainer died before the read: nothing was imported for good.
        self.assertTrue(os.path.exists(pending))
        fixture.set_mode(fake, "ok")
        self.assertEqual(self.send(state, fake, "D finished").returncode, 0)
        fixture.wait_drained(state)
        # The old notices first, in their order; each message has its id,
        # and the three the dead drainer's turn may have read say so.
        self.assertEqual(self.blocks(fixture.calls(fake)[-1]["text"]), [
            (f"message pending-1 {MAY_REPEAT}:", "A finished"),
            (f"message pending-2 {MAY_REPEAT}:", "B finished"),
            (f"message 1 {MAY_REPEAT}:", "C finished"),
            ("message 2:", "D finished")])
        self.assertFalse(os.path.exists(pending))
        self.assertEqual(fixture.inbox_names(state), [])

    def test_the_ack_follows_each_backends_read(self):
        # claude: the replayed user message (--replay-user-messages); agy:
        # the user_input step; opencode names no such event, so its turn
        # reads at a turn that ends without an error.
        for kind, acked in (("claude", True), ("agy", True),
                            ("opencode", False)):
            with self.subTest(kind=kind):
                state, fake = self.coordinator(kind)
                fixture.set_mode(fake, "quota")
                self.assertEqual(
                    self.send(state, fake, "seen").returncode, 0)
                fixture.wait_drained(state)
                self.assertIn("quota exceeded", fixture.drain_log(state))
                self.assertEqual(fixture.inbox_texts(state),
                                 [] if acked else ["seen"])
                fixture.set_mode(fake, "ok")
                self.assertEqual(
                    self.send(state, fake, "next").returncode, 0)
                fixture.wait_drained(state)
                text = fixture.calls(fake)[-1]["text"]
                self.assertEqual("seen" in text, not acked, text)
                self.assertIn("next", text)
                self.assertEqual(fixture.inbox_names(state), [])

    def test_a_turn_that_fails_before_its_read_keeps_the_message(self):
        state, fake = self.coordinator()
        fixture.set_mode(fake, "fail")
        done = self.send(state, fake, "kept")
        # The status says only that the message is durably queued.
        self.assertEqual(done.returncode, 0, done.stderr)
        fixture.wait_drained(state)
        self.assertEqual(fixture.inbox_texts(state), ["kept"])
        self.assertIn("login expired", fixture.drain_log(state))
        # The drainer does not try the failed batch again by itself: one
        # call. The next message is the event for the next try.
        self.assertEqual(len(fixture.calls(fake)), 1)
        fixture.set_mode(fake, "ok")
        self.assertEqual(self.send(state, fake, "next").returncode, 0)
        fixture.wait_drained(state)
        text = fixture.calls(fake)[-1]["text"]
        self.assertLess(text.index("kept"), text.index("next"))
        self.assertEqual(fixture.inbox_names(state), [])

    def test_an_unreadable_pending_file_is_no_message_to_drain(self):
        state, fake = self.coordinator()
        with open(state + ".pending.jsonl", "w", encoding="utf-8") as f:
            f.write('"A finished"\ncorrupt middle\n"B finished"\n')
        # A sweep finds no message it can read: it starts no drainer.
        self.assertEqual(self.send(state, fake).returncode, 0)
        fixture.wait_drained(state)
        self.assertEqual(fixture.drain_log(state), "")
        # A message's drainer reports the file once, and its turn runs.
        self.assertEqual(self.send(state, fake, "m1").returncode, 0)
        fixture.wait_drained(state)
        log = fixture.drain_log(state)
        self.assertEqual(log.count("cannot read pending"), 1, log)
        self.assertIn("m1", fixture.calls(fake)[-1]["text"])
        self.assertEqual(self.send(state, fake).returncode, 0)
        fixture.wait_drained(state)
        self.assertEqual(fixture.drain_log(state), log)
        self.assertEqual(len(fixture.calls(fake)), 1)

    def test_the_drainer_runs_the_code_under_test_not_the_main_checkout(self):
        # F967: a send run from a lane started a drainer that re-executed
        # the main checkout's copy (reload_from_main), so a change to main
        # broke tests of this tree (its admit call vs the admit stub).
        state, fake = self.coordinator()
        argv = fixture.session_argv(state, fake, "m1")
        self.assertEqual(self.send(state, fake, "m1").returncode, 0)
        fixture.wait_drained(state)
        (line,) = [
            line for line in fixture.drain_log(state).splitlines()
            if line.startswith("foreman_session: code: ")]
        script = os.path.realpath(argv[2])
        self.assertEqual(os.path.realpath(line.split()[-1]), script)
        # The copy is its own main, and the code it runs is this tree's.
        self.assertEqual(liveness_scan.main_copy(argv[2]), script)
        self.assertEqual(line.split()[2], liveness_scan.code_identity(
            foreman_session.__file__))

    def fake_agents(self, siblings=("foreman_session.py", "admission.py"),
                    bad=None):
        """A tools/agents tree for the copy: (agents directory, the root
        above it)."""
        root = tempfile.mkdtemp(prefix="fake_repo_")
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        agents = os.path.join(root, "tools", "agents")
        os.makedirs(os.path.join(agents, "config"))
        os.makedirs(os.path.join(root, "docs", "plan", "efforts"))
        for name in siblings:
            with open(os.path.join(agents, name), "w",
                      encoding="utf-8") as f:
                f.write("import os\n" + (
                    "import absent_sibling\n" if name == bad else ""))
        for path in (os.path.join(agents, "config", "x.toml"),
                     os.path.join(root, "docs", "plan", "efforts",
                                  "README.md")):
            with open(path, "w", encoding="utf-8") as f:
                f.write("x\n")
        return agents, root

    def copy_in(self, temp):
        agents, _ = self.fake_agents()
        script = fixture._copy_of_the_code_under_test(agents, temp)
        self.addCleanup(shutil.rmtree, os.path.dirname(os.path.dirname(
            os.path.dirname(script))), ignore_errors=True)
        return script

    def test_the_copy_lies_outside_a_lane_whatever_tmpdir_is(self):
        # foreman.worker_env sets TMPDIR to <lane>/.review/tmp; a TMPDIR
        # that is the lane itself must not put the copy in it either.
        base = tempfile.mkdtemp(prefix="lanes_", dir="/tmp")
        self.addCleanup(shutil.rmtree, base, ignore_errors=True)
        for temp in (os.path.join(base, "lanes", "lane-7", ".review", "tmp"),
                     os.path.join(base, "lanes", "lane-7")):
            os.makedirs(temp, exist_ok=True)
            with self.subTest(temp=temp):
                script = self.copy_in(temp)
                self.assertFalse(script.startswith(temp), script)
                self.assertEqual(liveness_scan.main_copy(script),
                                 os.path.realpath(script))
        plain = os.path.join(base, "plain")
        os.makedirs(plain)
        self.assertTrue(self.copy_in(plain).startswith(plain))

    def test_a_module_the_code_imports_that_runfiles_lack_is_an_error(self):
        for name in ("foreman_session.py", "admission.py"):
            agents, _ = self.fake_agents(bad=name)
            with self.subTest("imports", name=name):
                with self.assertRaisesRegex(
                        RuntimeError, name + " imports absent_sibling"):
                    fixture._copy_of_the_code_under_test(agents, None)

    def test_a_script_that_runfiles_lack_is_an_error(self):
        for name, other in (("foreman_session.py", "admission.py"),
                            ("admission.py", "foreman_session.py")):
            agents, _ = self.fake_agents(siblings=(other,))
            with self.subTest("missing", name=name):
                with self.assertRaisesRegex(RuntimeError, name):
                    fixture._copy_of_the_code_under_test(agents, None)

    def test_empty_stdout_leaves_no_blank_line_in_the_record(self):
        state = self.run_turn("fail")
        marks, others = self.turn_marks(state)
        self.assertEqual(marks, [("start", None), ("end", 1)])
        self.assertEqual(others, ["login expired"])

    def test_an_unwind_on_an_unended_event_line_keeps_the_end_mark_apart(
            self):
        state = self.run_turn("rawevent", raises=True, raise_on=3)
        marks, others = self.turn_marks(state)
        self.assertEqual([event for event, _ in marks], ["start", "end"])
        self.assertIn('{"type": "assistant"}', others)

    def test_the_copy_of_the_code_has_what_the_code_reads_beside_it(self):
        # F967: foreman_session.py, priority_class.py and tell.py read their
        # files relative to their own place, and each falls back silently
        # on an OSError.
        agents = os.path.dirname(fixture.SESSION_PY)
        root = os.path.dirname(os.path.dirname(agents))
        for path in (
                "tools/agents/config/coordinator_roles.toml",
                "tools/agents/config/priority_classes.toml",
                "tools/agents/admission.py",
                "tools/agents/admission_policy.py",
                "docs/plan/efforts/README.md"):
            with self.subTest(path):
                self.assertTrue(os.path.isfile(os.path.join(root, path)),
                                path)

    def test_an_ack_that_fails_is_reported_and_the_turn_runs_on(self):
        state, fake = self.coordinator()
        fixture.set_mode(fake, "unmark")
        self.assertEqual(self.send(state, fake, "m1").returncode, 0)
        fixture.wait_drained(state)
        log = fixture.drain_log(state)
        # The fake deleted the mark: the ack's unlink of it fails. The
        # drainer reports it with the message's id and does not die of it.
        self.assertIn("message(s) 1: the ack failed:", log)
        self.assertIn(state + ".mark", log)
        self.assertNotIn("Traceback", log)
        self.assertEqual(len(fixture.calls(fake)), 1)
        self.assertEqual(fixture.inbox_names(state), [])

    def test_stderr_written_after_stdout_closes_is_in_the_report(self):
        state, fake = self.coordinator()
        fixture.set_mode(fake, "lateerr")
        fixture.hold_next_turn(fake)
        watch = fixture.watch_closes(self, self.root)
        send = self.start_send(state, fake, "m1")
        fixture.wait_held(self, fake)
        # The fake has closed its stdout; the drainer closes the turn's
        # record once it has read that stdout to its end. Only then does
        # the fake write its error.
        fixture.wait_closed(self, watch, os.path.basename(state) +
                            ".turns.jsonl")
        fixture.release_turn(fake)
        self.assertEqual(send.wait(), 0)
        fixture.wait_drained(state)
        self.assertIn("late error", fixture.drain_log(state))
        events, lines = self.turn_marks(state)
        self.assertEqual(events, [("start", None), ("end", 1)])
        self.assertEqual(lines[-1], "late error")

    def test_a_name_given_twice_is_a_reported_bug(self):
        state, fake = self.coordinator()
        inbox_dir = state + ".inbox"
        os.makedirs(inbox_dir)
        with open(os.path.join(inbox_dir, "0" * 19 + "1"), "w",
                  encoding="utf-8") as f:
            f.write("planted")
        # A counter that went back: the next name is one already given.
        with open(state + ".seq", "w", encoding="utf-8") as f:
            f.write("0\n")
        done = self.send(state, fake, "m1")
        self.assertNotEqual(done.returncode, 0)
        self.assertIn("0" * 19 + "1", done.stderr)
        self.assertIn("given twice", done.stderr)
        fixture.wait_drained(state)
        self.assertFalse(any("m1" in call["text"]
                             for call in fixture.calls(fake)))

    def test_claude_coordinator_uses_autocompact_window_on_all_turns(self):
        for kind in ("claude", "agy", "opencode"):
            with self.subTest(kind=kind):
                state, fake = self.coordinator(kind, session=False)
                # The first send triggers the bootstrap turn (learns session ID)
                # and then the first message turn.
                self.assertEqual(self.send(state, fake, "m1").returncode, 0)
                fixture.wait_drained(state)
                # A later send triggers a subsequent turn with the saved
                # session.
                self.assertEqual(self.send(state, fake, "m2").returncode, 0)
                fixture.wait_drained(state)
                calls = fixture.calls(fake)
                self.assertEqual(len(calls), 3, calls)
                bootstrap, turn1, turn2 = calls
                if kind == "claude":
                    for turn in (bootstrap, turn1, turn2):
                        self.assertIn("--autocompact", turn["argv"])
                        idx = turn["argv"].index("--autocompact")
                        self.assertEqual(turn["argv"][idx + 1], "300000")
                else:
                    for turn in (bootstrap, turn1, turn2):
                        self.assertNotIn("--autocompact", turn["argv"])

    def test_claude_coordinator_allows_the_cross_session_tools(self):
        for kind in ("claude", "agy", "opencode"):
            with self.subTest(kind=kind):
                state, fake = self.coordinator(kind, session=False)
                # The first send triggers the bootstrap turn (learns session ID)
                # and then the first message turn.
                self.assertEqual(self.send(state, fake, "m1").returncode, 0)
                fixture.wait_drained(state)
                # A later send triggers a subsequent turn with the saved
                # session.
                self.assertEqual(self.send(state, fake, "m2").returncode, 0)
                fixture.wait_drained(state)
                calls = fixture.calls(fake)
                self.assertEqual(len(calls), 3, calls)
                bootstrap, turn1, turn2 = calls
                if kind == "claude":
                    # Every turn may reach "Dircachefs Main" (F391): the write
                    # tools plus the cross-session tools, in one --allowedTools.
                    for turn in (bootstrap, turn1, turn2):
                        self.assertEqual(
                            turn["argv"].count("--allowedTools"), 1)
                        idx = turn["argv"].index("--allowedTools")
                        allowed = turn["argv"][idx + 1].split(",")
                        for tool in foreman.CLAUDE_WRITE_TOOLS.split(","):
                            self.assertIn(tool, allowed)
                        for tool in ("SendMessage", "ListAgents", "ToolSearch"):
                            self.assertIn(tool, allowed)
                else:
                    for turn in (bootstrap, turn1, turn2):
                        self.assertNotIn("--allowedTools", turn["argv"])


if __name__ == "__main__":
    unittest.main()
