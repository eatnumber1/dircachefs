# SPDX-License-Identifier: MIT
"""Tests of the inbox of foreman_session.py (formal/README-foreman-inbox.md),
with real processes: every send is a foreman_session.py process, the drainer
is the one it starts and the coordinator is a fake CLI (session_fixture).
Nothing sleeps: a test waits on fifos, locks and processes, and a timeout is
only a hang guard."""

import fcntl
import json
import os
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
import unittest.mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import foreman
import foreman_session
import session_fixture as fixture
import wake_orchestrator

MAY_REPEAT = ("may repeat one you already read; if you acted on it, do not "
              "act again")


class InboxTest(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = temp.name
        self.lane = os.path.join(self.root, "lane")
        os.makedirs(self.lane)
        self.environ = {"PATH": os.environ["PATH"], "HOME": self.root}

    def coordinator(self, kind="claude", session=True):
        """A saved coordinator of `kind` and its fake CLI: (state, fake)."""
        fake = fixture.make_fake(
            os.path.join(self.root, "bin", "fake_" + kind), kind)
        self.addCleanup(fixture.unblock, fake)
        state = os.path.join(self.root, kind + ".json")
        fixture.save_state(state, self.lane, kind, session=session)
        return state, fake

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
        # F534: the messages that landed during the turn stream into it, in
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
        # The drainer's listing after the turn read m2: one drainer ran
        # both turns, and no sender did.
        self.assertEqual(turn1["ppid"], turn2["ppid"])
        self.assertNotIn(turn1["ppid"], (first.pid, second.pid))

    def test_a_message_sent_during_a_turn_is_streamed_into_the_running_cli(
            self):
        # F534: a turn can last for hours; its inbox must not wait for it.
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
        with feed.lock:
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
        with feed.lock:
            self.assertFalse(feed.deliver())
        with open(files.mark, encoding="utf-8") as f:
            self.assertEqual(f.read(), "old\n")

    def test_an_interactive_session_is_not_streamed_into(self):
        stdin = tempfile.TemporaryFile("w+", encoding="utf-8")
        self.addCleanup(stdin.close)
        feed, files = self.live_feed(stdin)
        self.set_mode(files.state, "interactive")
        with feed.lock:
            self.assertFalse(feed.deliver())
        self.assertEqual(len(fixture.inbox_names(files.state)), 1)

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

    def test_an_interactive_session_gets_no_turn_and_keeps_its_messages(self):
        state, fake = self.coordinator()
        self.set_mode(state, "interactive")

        done = self.send(state, fake, "m1")

        self.assertEqual(done.returncode, 0, done.stderr)
        fixture.wait_drained(state)
        self.assertEqual(fixture.calls(fake), [])
        self.assertEqual(len(fixture.inbox_names(state)), 1)

    def test_messages_kept_for_an_interactive_session_are_read_once_headless(
            self):
        state, fake = self.coordinator()
        self.set_mode(state, "interactive")
        self.send(state, fake, "m1")
        self.send(state, fake, "m2")
        self.set_mode(state, None)

        self.send(state, fake)
        fixture.wait_drained(state)

        turn, = fixture.calls(fake)
        self.assertLess(turn["text"].index("m1"), turn["text"].index("m2"))
        self.assertEqual(fixture.inbox_names(state), [])

    def test_a_drainer_stops_when_its_session_turns_interactive(self):
        state, fake = self.coordinator()
        fixture.hold_next_turn(fake)
        first = self.start_send(state, fake, "m1")
        fixture.wait_held(self, fake)
        self.set_mode(state, "interactive")
        self.assertEqual(self.send(state, fake, "m2").returncode, 0)
        fixture.release_turn(fake)
        self.assertEqual(first.wait(), 0)
        fixture.wait_drained(state)

        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])
        self.assertEqual(len(fixture.inbox_names(state)), 1)

    def test_a_mark_removed_as_the_drainer_releases_is_not_missed(self):
        state, fake = self.coordinator()
        self.set_mode(state, "interactive")
        self.assertEqual(self.send(state, fake, "m1").returncode, 0)
        files = foreman_session.Files(state)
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
            foreman_session.drain(files, lock, self.environ, bins)

        turn, = fixture.calls(fake)
        self.assertIn("m1", turn["text"])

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

    def test_a_name_given_twice_is_a_reported_bug(self):
        state, fake = self.coordinator()
        inbox = state + ".inbox"
        os.makedirs(inbox)
        with open(os.path.join(inbox, "0" * 19 + "1"), "w",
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
