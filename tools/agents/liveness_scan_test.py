# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for liveness_scan: the predicates P1 to P7 over fixture session
directories and process tables, and the dedup of their findings.

docs/plan/notes/liveness-scan-2026-11-07.md defines each predicate. Nothing
here but RealKillTest reads /proc, the real clock or a real foreman: a
process is a Proc(pid, ppid, start, argv, cwd, ticks) with `start` in epoch
seconds and `ticks` the raw starttime, a lock is a Lock(holder, waiters), and
the session directory is a temporary one.
"""

import contextlib
import io
import json
import os
import shutil
import signal
import subprocess
import tempfile
import time
import unittest
from unittest import mock

import liveness_scan as scan
from liveness_scan import Lock, Proc

MAIN = "/main/tools/agents/foreman_session.py"
MAIN_MTIME = 1000.0
LAMPORT = "foreman-11"
DENIED = ('foreman_session: message(s) 7: permission denied: Bash '
          '{"command": "cat x"}; read, so not sent again')
COMPLY = "foreman_session: comply refusal rule-no-direct-test-run, " \
         "turn continues"


def drainer(pid, state, path=MAIN, start=2000.0):
    return Proc(pid, 1, start, ["python3", "-I", path, state,
                                "--drain-fd", "5"], ticks=int(start))


def claude(pid, ppid, start=2001.0):
    return Proc(pid, ppid, start, ["claude", "-p", "--resume", "S1"],
                ticks=int(start))


def tool(pid, ppid, argv=("sleep", "100")):
    return Proc(pid, ppid, 2002.0, list(argv), ticks=2002)


class Fixture(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = temp.name

    def foreman(self, name="foreman-9", mode=None, unread=(), marked=(),
                events=({"type": "result"},), log=(), turns_newer=True,
                lane="/l", unread_at=4000, text=""):
        """A session of NAME with unread messages of TEXT; returns its
        STATE path."""
        state = os.path.join(self.dir, name + ".session.json")
        data = {"lane": lane, "model": "m", "backend": "claude",
                "session": "S1"}
        if mode:
            data["mode"] = mode
        with open(state, "w", encoding="utf-8") as f:
            json.dump(data, f)
        inbox = state + ".inbox"
        os.makedirs(inbox, exist_ok=True)
        for n in list(unread) + list(marked):
            name = os.path.join(inbox, "%020d" % n)
            with open(name, "w", encoding="utf-8") as f:
                f.write(text)
            os.utime(name, (unread_at,) * 2)
        with open(state + ".mark", "w", encoding="utf-8") as f:
            f.write(" ".join("%020d" % n for n in marked))
        with open(state + ".turns.jsonl", "w", encoding="utf-8") as f:
            f.write("not json\n")
            for event in events:
                f.write(json.dumps(event) + "\n")
        with open(state + ".drain.log", "w", encoding="utf-8") as f:
            f.write("".join(line + "\n" for line in log))
        older, newer = 5000, 6000
        os.utime(state + ".drain.log",
                 (older if turns_newer else newer,) * 2)
        os.utime(state + ".turns.jsonl",
                 (newer if turns_newer else older,) * 2)
        return state

    def evaluate(self, procs, locks=(), mtime=MAIN_MTIME, code=""):
        return scan.evaluate(scan.read_foremen(self.dir), procs, locks,
                             scan.MainInfo(MAIN, mtime, code))

    def defer(self, state, reason="quota", at="T9"):
        """STATE is deferred by admission: the file foreman_session writes."""
        with open(state + ".deferred", "w", encoding="utf-8") as f:
            json.dump({"reason": reason, "at": at}, f)

    def found(self, procs, predicate, **kw):
        return [f for f in self.evaluate(procs, **kw)
                if f.predicate == predicate]


class HeldTest(Fixture):

    def test_idle_cli_with_unread_is_held_and_killed_by_pid(self):
        state = self.foreman(unread=[1])
        [f] = self.found([drainer(10, state), claude(11, 10)], "P1")
        self.assertEqual(("foreman-9", "foreman-18"),
                         (f.foreman, f.owner))
        self.assertEqual(("kill", claude(11, 10)), f.remedy)

    def test_a_message_that_arrived_after_the_result_is_not_held(self):
        # A broadcast reaches foremen one by one; the drainer has yet to
        # read this one, so the idle CLI is not stuck.
        state = self.foreman(unread=[1], unread_at=7000)
        self.assertEqual([], self.found([drainer(10, state),
                                         claude(11, 10)], "P1"))

    def test_a_live_tool_child_means_not_idle(self):
        state = self.foreman(unread=[1])
        procs = [drainer(10, state), claude(11, 10),
                 tool(12, 11, ["python3", "bazel_gate.py", "bazel"]),
                 tool(13, 12, ["bazel", "test"])]
        self.assertEqual([], self.found(procs, "P1"))

    def test_last_event_not_a_result_is_not_held(self):
        state = self.foreman(unread=[1], events=[{"type": "result"},
                                                 {"type": "assistant"}])
        self.assertEqual([], self.found([drainer(10, state),
                                         claude(11, 10)], "P1"))

    def test_no_unread_is_not_held(self):
        state = self.foreman(unread=[], marked=[1])
        self.assertEqual([], self.found([drainer(10, state),
                                         claude(11, 10)], "P1"))

    def test_two_clis_are_reported_without_a_remedy(self):
        state = self.foreman(unread=[1])
        [f] = self.found([drainer(10, state), claude(11, 10),
                          claude(12, 10)], "P1")
        self.assertIsNone(f.remedy)

    def test_only_a_direct_child_of_the_drainer_is_the_cli(self):
        state = self.foreman(unread=[1])
        [f] = self.found([drainer(10, state), tool(20, 10, ["sh"]),
                          claude(21, 20)], "P1")
        self.assertIsNone(f.remedy)


class CodeIdentityTest(Fixture):
    def tree(self, name, text):
        directory = os.path.join(self.dir, name)
        os.makedirs(directory)
        for module, source in (("main.py", "import dep\n"), ("dep.py", text)):
            with open(os.path.join(directory, module), "w",
                      encoding="utf-8") as f:
                f.write(source)
        return os.path.join(directory, "main.py")

    def test_the_identity_is_of_the_code_not_of_the_path(self):
        self.assertEqual(scan.code_identity(self.tree("a", "X = 1\n")),
                         scan.code_identity(self.tree("b", "X = 1\n")))

    def test_a_changed_sibling_module_changes_the_identity(self):
        self.assertNotEqual(scan.code_identity(self.tree("a", "X = 1\n")),
                            scan.code_identity(self.tree("b", "X = 2\n")))


class StaleTest(Fixture):

    def test_a_drainer_from_another_path(self):
        state = self.foreman()
        [f] = self.found([drainer(10, state, path="/lane/x.py")], "P2")
        self.assertEqual("foreman-18", f.owner)
        self.assertIsNone(f.remedy)

    def test_a_drainer_older_than_main_s_file(self):
        state = self.foreman()
        self.assertEqual(1, len(self.found([drainer(10, state, start=900.0)],
                                           "P2")))

    def test_one_report_per_drainer_whatever_main_s_mtime(self):
        # A later edit of main's files must not make a new finding of the
        # same stale drainer, until Corbato's roll-over replaces it.
        state = self.foreman()
        procs = [drainer(10, state, start=900.0)]
        [first] = self.found(procs, "P2", mtime=1000.0)
        [later] = self.found(procs, "P2", mtime=1200.0)
        self.assertEqual(first.fingerprint, later.fingerprint)

    def test_a_drainer_older_than_main_before_a_turn_is_expected(self):
        # A drainer reloads from main before each batch of turns: one that
        # began before main changed heals at its next batch, so it is no
        # stall until a turn has ended with a result since the change.
        state = self.foreman()  # its last turn ended at 6000
        procs = [drainer(10, state, start=900.0)]
        self.assertEqual([], self.found(procs, "P2", mtime=7000.0))
        self.assertEqual(1, len(self.found(procs, "P2", mtime=5000.0)))

    def test_a_reloaded_drainer_on_main_s_code_is_fine(self):
        # execve keeps the start time; the drain log says what it loaded.
        state = self.foreman(
            log=["foreman_session: code: abc123abc123 10 " + MAIN])
        procs = [drainer(10, state, start=900.0)]
        self.assertEqual([], self.found(procs, "P2", code="abc123abc123"))

    def test_a_drainer_that_loaded_other_code_is_stale(self):
        state = self.foreman(
            log=["foreman_session: code: 111111111111 10 " + MAIN])
        procs = [drainer(10, state, start=900.0)]
        self.assertEqual(1, len(self.found(procs, "P2",
                                           code="abc123abc123")))

    def test_a_turn_in_progress_is_not_a_missed_reload(self):
        # A live-feed turn writes into turns.jsonl as it runs, so its
        # mtime is newer than main's change: only a result ends a turn.
        state = self.foreman(events=[{"type": "result"},
                                     {"type": "assistant"}])
        procs = [drainer(10, state, start=900.0)]
        self.assertEqual([], self.found(procs, "P2", mtime=5000.0))

    def test_the_last_code_line_of_the_log_wins(self):
        state = self.foreman(log=[
            "foreman_session: code: 111111111111 10 " + MAIN,
            "foreman_session: reload: code 111111111111 -> abc123abc123",
            "foreman_session: code: abc123abc123 10 " + MAIN])
        procs = [drainer(10, state, start=900.0)]
        self.assertEqual([], self.found(procs, "P2", code="abc123abc123"))

    def test_cli_output_in_the_log_is_not_a_code_line(self):
        state = self.foreman(log=[
            "foreman_session: code: 111111111111 10 " + MAIN,
            "claude said: code: abc123abc123 is fine"])
        procs = [drainer(10, state, start=900.0)]
        self.assertEqual(1, len(self.found(procs, "P2",
                                           code="abc123abc123")))

    def test_with_two_drainers_the_start_judges_each(self):
        # The log's identity is the newest drainer's: the old one, still
        # finishing its last listing, is judged by its start.
        state = self.foreman(log=["foreman_session: code: abc123abc123 11 "
                                  + MAIN])
        procs = [drainer(10, state, start=900.0),
                 drainer(11, state, start=2000.0)]
        [f] = self.found(procs, "P2", code="abc123abc123")
        self.assertEqual("drainers [10]", f.fingerprint)

    def test_a_newer_drainer_that_exited_does_not_vouch_for_a_lone_one(self):
        # B logged main's identity (pid 11) and exited; A (pid 10) still
        # runs old code and is alone now.
        state = self.foreman(log=["foreman_session: code: abc123abc123 11 "
                                  + MAIN])
        procs = [drainer(10, state, start=900.0)]
        [f] = self.found(procs, "P2", code="abc123abc123")
        self.assertEqual("drainers [10]", f.fingerprint)

    def test_main_info_carries_the_identity_of_main_s_files(self):
        main = os.path.join(self.dir, "main")
        os.makedirs(main)
        script = os.path.join(main, "foreman_session.py")
        with open(script, "w", encoding="utf-8") as f:
            f.write("import json\n")
        original = scan.main_checkout
        scan.main_checkout = lambda: main
        self.addCleanup(setattr, scan, "main_checkout", original)
        info = scan.read_main_info()
        self.assertEqual(script, info.script)
        self.assertEqual(scan.code_identity(script), info.code)

    def test_a_current_drainer_of_main_is_fine(self):
        state = self.foreman()
        self.assertEqual([], self.found([drainer(10, state)], "P2"))


class DeliveryTest(Fixture):

    def test_unread_and_no_drainer_is_undelivered(self):
        self.foreman(unread=[3])
        [f] = self.found([], "P3")
        self.assertEqual("foreman-18", f.owner)

    def test_a_drainer_alive_is_not_undelivered(self):
        state = self.foreman(unread=[3])
        self.assertEqual([], self.found([drainer(10, state)], "P3"))

    def test_interactive_is_a_missing_reader_not_undelivered(self):
        self.foreman(name="foreman-15", mode="interactive", unread=[3])
        self.assertEqual([], self.found([], "P3"))
        [f] = self.found([], "P5")
        self.assertEqual("foreman-15", f.foreman)

    def test_no_unread_no_finding(self):
        self.foreman()
        self.assertEqual([], self.evaluate([]))

    def test_a_deferred_coordinator_is_not_undelivered(self):
        self.defer(self.foreman(unread=[3]))
        self.assertEqual([], self.found([], "P3"))

    def test_the_fingerprint_does_not_grow_with_the_unread(self):
        self.foreman(unread=[3])
        [before] = self.found([], "P3")
        self.foreman(unread=[3, 4, 5])
        [after] = self.found([], "P3")
        self.assertEqual(before.fingerprint, after.fingerprint)
        self.assertIn("5", " ".join(after.evidence))

    def test_the_p5_fingerprint_does_not_grow_with_the_unread(self):
        self.foreman(name="foreman-15", mode="interactive", unread=[3])
        [before] = self.found([], "P5")
        self.foreman(name="foreman-15", mode="interactive",
                     unread=[3, 4, 5])
        [after] = self.found([], "P5")
        self.assertEqual(before.fingerprint, after.fingerprint)

    def test_the_scan_s_own_messages_are_not_unread_work(self):
        self.foreman(unread=[3, 4], text="liveness scan: foreman-9 P3; x")
        self.assertEqual([], self.found([], "P3"))
        self.foreman(name="foreman-15", mode="interactive", unread=[3],
                     text="liveness scan: foreman-15 P5; x")
        self.assertEqual([], self.found([], "P5"))

    def test_a_message_beside_the_scan_s_own_is_work(self):
        state = self.foreman(unread=[3], text="liveness scan: x")
        with open(os.path.join(state + ".inbox", "%020d" % 4), "w",
                  encoding="utf-8") as f:
            f.write("[deciding] land it")
        [f] = self.found([], "P3")
        self.assertIn("%020d" % 4, " ".join(f.evidence))


class DeniedTest(Fixture):

    def test_a_hard_denial_as_the_last_line_is_a_stopped_foreman(self):
        self.foreman(log=["x", DENIED], turns_newer=False)
        [f] = self.found([], "P4")
        self.assertEqual("foreman-9", f.owner)

    def test_a_later_turn_clears_it(self):
        self.foreman(log=[DENIED], turns_newer=True)
        self.assertEqual([], self.found([], "P4"))

    def test_a_later_log_line_clears_it(self):
        self.foreman(log=[DENIED, "foreman_session: turn ended"],
                     turns_newer=False)
        self.assertEqual([], self.found([], "P4"))

    def test_a_comply_refusal_is_not_a_denial(self):
        self.foreman(log=[COMPLY], turns_newer=False)
        self.assertEqual([], self.found([], "P4"))


class GateWaitTest(Fixture):

    def two(self):
        a = self.foreman(name="foreman-9")
        b = self.foreman(name="foreman-8")
        return [drainer(10, a), claude(11, 10), tool(12, 11, ["gate"]),
                drainer(20, b), claude(21, 20), tool(22, 21, ["bazel"])]

    def test_a_wait_on_a_live_holder_is_the_gate_working(self):
        self.assertEqual([], self.found(self.two(), "P6",
                                        locks=[Lock(22, [12])]))

    def test_a_wait_on_a_holder_that_is_gone_is_a_stall(self):
        [f] = self.found(self.two(), "P6", locks=[Lock(999, [12])])
        self.assertEqual("foreman-9", f.foreman)
        self.assertEqual("unknown", f.owner)
        self.assertIn("999", " ".join(f.evidence))

    def test_a_cycle_of_waits_is_a_stall_for_each_member(self):
        found = self.found(self.two(), "P6",
                           locks=[Lock(22, [12]), Lock(12, [22])])
        self.assertEqual(["foreman-8", "foreman-9"],
                         sorted(f.foreman for f in found))
        self.assertIn("cycle", " ".join(found[0].evidence))

    def test_a_chain_ending_in_a_live_runner_is_not_a_stall(self):
        procs = self.two() + [tool(32, 1, ["bazel"])]
        self.assertEqual([], self.found(
            procs, "P6", locks=[Lock(22, [12]), Lock(32, [22])]))

    def test_a_chain_ending_in_a_gone_holder_is_a_stall(self):
        found = self.found(self.two(), "P6",
                           locks=[Lock(22, [12]), Lock(999, [22])])
        self.assertEqual(["foreman-8", "foreman-9"],
                         sorted(f.foreman for f in found))

    def test_no_waiter_no_finding(self):
        a = self.foreman()
        procs = [drainer(10, a), claude(11, 10), tool(12, 11)]
        self.assertEqual([], self.found(procs, "P6", locks=[Lock(12, [])]))

    def test_a_waiter_that_is_no_foreman_s_is_ignored(self):
        a = self.foreman()
        procs = [drainer(10, a), claude(11, 10), tool(99, 1)]
        self.assertEqual([], self.found(procs, "P6", locks=[Lock(12, [99])]))


class DedupTest(unittest.TestCase):

    def finding(self, fingerprint="f1", remedy=None):
        return scan.Finding("foreman-9", "P3", "foreman-18", fingerprint,
                            ["unread 3"], remedy)

    def test_confirmed_at_the_second_sighting_only(self):
        first, _, _, ledger = scan.confirm([self.finding()], {})
        self.assertEqual([], first)
        second, _, _, ledger = scan.confirm([self.finding()], ledger)
        self.assertEqual(1, len(second))

    def test_reported_once_per_state(self):
        ledger = {}
        confirmed = []
        for _ in range(5):
            new, _, _, ledger = scan.confirm([self.finding()], ledger)
            confirmed += new
        self.assertEqual(1, len(confirmed))

    def test_a_changed_fingerprint_is_the_same_state(self):
        _, _, _, ledger = scan.confirm([self.finding("f1")], {})
        new, _, _, ledger = scan.confirm([self.finding("f1")], ledger)
        self.assertEqual(1, len(new))
        for _ in range(3):
            new, _, _, ledger = scan.confirm([self.finding("f2")], ledger)
            self.assertEqual([], new)

    def test_a_state_ends_at_the_second_absence_and_the_next_is_new(self):
        ledger = {}
        for _ in range(2):
            _, _, _, ledger = scan.confirm([self.finding()], ledger)
        _, ends, _, ledger = scan.confirm([], ledger)
        self.assertEqual([], ends)
        _, ends, _, ledger = scan.confirm([], ledger)
        self.assertEqual(["foreman-9"], [e.foreman for e in ends])
        _, ends, _, ledger = scan.confirm([], ledger)
        self.assertEqual([], ends)
        new, _, _, ledger = scan.confirm([self.finding()], ledger)
        self.assertEqual([], new)
        new, _, _, ledger = scan.confirm([self.finding()], ledger)
        self.assertEqual(1, len(new))

    def test_the_input_ledger_is_not_changed(self):
        ledger = {}
        scan.confirm([self.finding()], ledger)
        self.assertEqual({}, ledger)


class ScanTest(Fixture):

    def setUp(self):
        super().setUp()
        self.sent, self.killed = [], []
        self.ledger = os.path.join(self.dir, "ledger.json")
        self.log = os.path.join(self.dir, "scan.log")

    def run_scan(self, procs, locks=(), send=None, **kw):
        return scan.scan(self.dir, procs, locks,
                         scan.MainInfo(MAIN, MAIN_MTIME), self.ledger,
                         self.log, LAMPORT, **kw,
                         send=send or (
                             lambda to, text: self.sent.append((to, text))),
                         kill=self.killed.append)

    def test_report_goes_to_the_owner_once_and_p1_is_killed_once(self):
        self.foreman(name="foreman-18")  # Corbato, the owner of P1
        state = self.foreman(unread=[1])
        procs = [drainer(10, state), claude(11, 10)]
        self.run_scan(procs)
        self.assertEqual([], self.sent + self.killed)
        self.run_scan(procs)
        self.run_scan(procs)
        self.assertEqual([claude(11, 10)], self.killed)
        [(to, text)] = self.sent
        self.assertEqual("foreman-18", to)
        self.assertIn("foreman-9", text)
        self.assertIn("P1", text)
        self.assertIn("foreman-18", text)

    def test_a_finding_goes_to_its_owner_not_to_lamport(self):
        state = self.foreman(name="foreman-9", events=[
            {"type": "result", "result": CLAIM}])
        procs = [drainer(10, state), claude(11, 10)]
        self.run_scan(procs)
        self.run_scan(procs)
        self.assertEqual([("foreman-9", True)],
                         [(to, "P7" in text) for to, text in self.sent])

    def test_a_finding_never_goes_to_the_inbox_it_is_about(self):
        self.foreman(name="foreman-18", unread=[1])  # P3, owner foreman-18
        self.run_scan([])
        self.run_scan([])
        self.assertEqual([LAMPORT], [to for to, _ in self.sent])

    def test_a_report_that_adds_an_unread_is_not_reported_again(self):
        # Lamport is stuck, Corbato has no session: the P3 about Lamport
        # goes into Lamport's own inbox, which each report grows.
        state = self.foreman(name=LAMPORT, unread=[1])
        count = [1]

        def into_inbox(to, text):
            self.sent.append((to, text))
            count[0] += 1
            name = os.path.join(self.dir, to + ".session.json.inbox",
                                "%020d" % count[0])
            open(name, "w", encoding="utf-8").close()

        for _ in range(6):
            scan.scan(self.dir, [], (), scan.MainInfo(MAIN, MAIN_MTIME),
                      self.ledger, self.log, LAMPORT,
                      send=into_inbox, kill=self.killed.append)
        self.assertEqual([LAMPORT], [to for to, _ in self.sent])

    def test_a_deferral_whose_sweep_tries_it_sends_no_notice(self):
        # Main, 2026-11-15, row F983: each sweep's try started a drainer for
        # a moment, which cleared the P3, so the next scans reported it
        # again.
        state = self.foreman(name="foreman-9", unread=[3, 4])
        self.defer(state)
        for _ in range(3):
            self.run_scan([])
            self.run_scan([])
            self.run_scan([drainer(10, state)])
        self.assertEqual([], self.sent)

    def test_a_flap_of_one_scan_does_not_end_the_state(self):
        self.foreman(name="foreman-18")  # the owner has a session
        self.foreman(name="foreman-9", unread=[3])
        for _ in range(2):
            self.run_scan([])
        shutil.rmtree(os.path.join(self.dir, "foreman-9.session.json.inbox"))
        self.run_scan([])  # one scan sees nothing
        self.foreman(name="foreman-9", unread=[3])
        for _ in range(3):
            self.run_scan([])
        self.assertEqual(1, len(self.sent))

    def test_a_state_is_reported_when_it_ends_and_once(self):
        self.foreman(name="foreman-18")
        self.foreman(name="foreman-9", unread=[3])
        for _ in range(2):
            self.run_scan([])
        shutil.rmtree(os.path.join(self.dir, "foreman-9.session.json.inbox"))
        for _ in range(4):
            self.run_scan([])
        self.assertEqual([False, True],
                         ["ended" in text for _, text in self.sent])
        self.assertIn("foreman-9 P3", self.sent[1][1])

    def test_a_failed_end_report_is_retried(self):
        self.foreman(name="foreman-18")
        self.foreman(name="foreman-9", unread=[3])
        for _ in range(2):
            self.run_scan([])
        shutil.rmtree(os.path.join(self.dir, "foreman-9.session.json.inbox"))

        def broken(to, text):
            raise OSError("no")

        for _ in range(3):
            self.run_scan([], send=broken)
        self.assertEqual(1, len(self.sent))  # only the start report
        self.run_scan([])
        self.run_scan([])
        self.assertEqual([False, True],
                         ["ended" in text for _, text in self.sent])

    def test_a_changed_fingerprint_inside_a_state_is_not_reported(self):
        state = self.foreman(name="foreman-9")
        one = [drainer(10, state, path="/lane/x.py")]
        two = one + [drainer(11, state, path="/lane/x.py")]
        for procs in (one, one, two, two, two):
            self.run_scan(procs)
        self.assertEqual(1, len(self.sent))

    def test_the_waiting_deferred_are_written_for_the_dashboard(self):
        state = self.foreman(name="foreman-20", unread=[3])
        self.defer(state)
        path = os.path.join(self.dir, "waiting.json")
        self.run_scan([], waiting_path=path)
        self.run_scan([], waiting_path=path)
        with open(path, encoding="utf-8") as f:
            self.assertEqual(
                [{"foreman": "foreman-20", "reason": "quota", "at": "T9"}],
                json.load(f)["waiting"])
        self.assertEqual([], self.sent)

    def test_a_p1_remedy_is_applied_to_each_confirmed_fingerprint(self):
        # The CLI killed at the start of a state hangs again, with a new
        # result, before two scans in a row see no P1: still the same
        # state, so no new report, but the new CLI must be killed too.
        self.foreman(name="foreman-18")
        state = self.foreman(unread=[1])
        first = [drainer(10, state), claude(11, 10)]
        for _ in range(2):
            self.run_scan(first)
        state = self.foreman(unread=[1], events=[{"type": "result"},
                                                 {"type": "result"}])
        second = [drainer(10, state), claude(21, 10)]
        for _ in range(3):
            self.run_scan(second)
        self.assertEqual([claude(11, 10), claude(21, 10)], self.killed)
        self.assertEqual(1, len(self.sent))

    def test_scan_returns_only_the_starts_whose_report_was_sent(self):
        self.foreman(name="foreman-18")
        self.foreman(name="foreman-9", unread=[3])

        def broken(to, text):
            raise OSError("no")

        self.run_scan([])
        self.assertEqual([], self.run_scan([], send=broken))
        [started] = self.run_scan([])
        self.assertEqual("foreman-9", started.foreman)

    def test_a_failed_waiting_write_does_not_lose_the_ledger(self):
        self.foreman(name="foreman-18")
        self.foreman(name="foreman-9", unread=[3])
        path = os.path.join(self.dir, "no-such-dir", "waiting.json")
        for _ in range(4):
            self.run_scan([], waiting_path=path)
        self.assertEqual(1, len(self.sent))
        with open(self.log, encoding="utf-8") as f:
            self.assertIn("waiting write failed", f.read())

    def test_p1_does_not_name_the_unread_in_its_fingerprint(self):
        state = self.foreman(unread=[1])
        procs = [drainer(10, state), claude(11, 10)]
        [before] = scan.evaluate(scan.read_foremen(self.dir), procs, (),
                                 scan.MainInfo(MAIN, MAIN_MTIME))
        self.foreman(unread=[1, 2])
        [after] = scan.evaluate(scan.read_foremen(self.dir), procs, (),
                                scan.MainInfo(MAIN, MAIN_MTIME))
        self.assertEqual(before.fingerprint, after.fingerprint)

    def test_a_denial_goes_to_the_denied_foreman(self):
        self.foreman(name="foreman-18", log=[DENIED], turns_newer=False)
        self.run_scan([])
        self.run_scan([])
        self.assertEqual(["foreman-18"], [to for to, _ in self.sent])

    def test_a_stale_drainer_of_the_owner_goes_to_the_owner(self):
        state = self.foreman(name="foreman-18")
        procs = [drainer(10, state, path="/old/foreman_session.py")]
        self.run_scan(procs)
        self.run_scan(procs)
        self.assertEqual(["foreman-18"], [to for to, _ in self.sent])

    def test_an_owner_with_no_session_goes_to_lamport(self):
        self.foreman(mode="interactive", unread=[1])  # P5, owner Brooks
        self.run_scan([])
        self.run_scan([])
        self.assertEqual([LAMPORT], [to for to, _ in self.sent])

    def test_the_log_records_each_report_and_remedy(self):
        state = self.foreman(unread=[1])
        procs = [drainer(10, state), claude(11, 10)]
        self.run_scan(procs)
        self.run_scan(procs)
        with open(self.log, encoding="utf-8") as f:
            text = f.read()
        self.assertEqual(2, len(text.splitlines()))
        self.assertIn("kill 11", text)

    def test_a_report_only_predicate_is_never_killed(self):
        self.foreman(unread=[3])
        for _ in range(3):
            self.run_scan([])
        self.assertEqual([], self.killed)
        self.assertEqual(1, len(self.sent))

    def test_a_state_that_goes_away_between_scans_is_not_reported(self):
        state = self.foreman(unread=[3])
        self.run_scan([])
        self.run_scan([drainer(10, state)])
        self.run_scan([])
        self.assertEqual([], self.sent)

    def test_a_failed_send_is_retried_at_the_next_scan(self):
        self.foreman(unread=[3])
        calls = []

        def flaky(to, text):
            calls.append(to)
            if len(calls) == 1:
                raise OSError("inbox")
            self.sent.append((to, text))
        for _ in range(3):
            scan.scan(self.dir, [], [], scan.MainInfo(MAIN, MAIN_MTIME),
                      self.ledger, self.log, LAMPORT, send=flaky,
                      kill=self.killed.append)
        self.assertEqual(1, len(self.sent))

    def test_a_turn_that_ended_between_report_and_kill_is_left_alone(self):
        state = self.foreman(unread=[1])
        procs = [drainer(10, state), claude(11, 10)]
        self.run_scan(procs)

        def send(to, text):
            self.sent.append((to, text))
            with open(state + ".turns.jsonl", "a", encoding="utf-8") as f:
                f.write(json.dumps({"type": "result"}) + "\n")

        scan.scan(self.dir, procs, (), scan.MainInfo(MAIN, MAIN_MTIME),
                  self.ledger, self.log, LAMPORT, send=send,
                  kill=self.killed.append)
        self.assertEqual(1, len(self.sent))
        self.assertEqual([], self.killed)


    def test_a_message_that_arrived_after_the_report_stops_the_kill(self):
        state = self.foreman(unread=[1])
        procs = [drainer(10, state), claude(11, 10)]
        self.run_scan(procs)

        def send(to, text):
            self.sent.append((to, text))
            name = state + ".inbox/%020d" % 2
            open(name, "w", encoding="utf-8").close()
            os.utime(name, (9000,) * 2)

        scan.scan(self.dir, procs, (), scan.MainInfo(MAIN, MAIN_MTIME),
                  self.ledger, self.log, LAMPORT, send=send,
                  kill=self.killed.append)
        self.assertEqual(1, len(self.sent))
        self.assertEqual([], self.killed)


class HookTest(Fixture):

    def run_with(self, environ):
        """The keyword arguments `run` gives scan for ENVIRON."""
        seen = {}
        with mock.patch.object(scan, "scan", lambda *a, **kw: seen.update(kw)):
            scan.run(self.dir, environ)
        return seen

    def test_the_waiting_file_lies_in_the_dashboard_directory(self):
        dashboard = os.path.join(self.dir, "dashboard")
        os.mkdir(dashboard)
        seen = self.run_with({"DCFS_DASHBOARD_DIR": dashboard})
        self.assertEqual(os.path.join(dashboard, scan.WAITING),
                         seen["waiting_path"])

    def test_no_dashboard_directory_is_no_waiting_file(self):
        seen = self.run_with(
            {"DCFS_DASHBOARD_DIR": os.path.join(self.dir, "none")})
        self.assertIsNone(seen["waiting_path"])

    def test_dry_run_prints_the_findings_as_json(self):
        self.foreman(unread=[3])
        out = io.StringIO()
        with mock.patch.object(scan, "read_procs", lambda: []), \
                mock.patch.object(scan, "read_locks", lambda: []), \
                mock.patch.object(scan, "read_main_info",
                                  lambda: scan.MainInfo(MAIN, MAIN_MTIME)), \
                contextlib.redirect_stdout(out):
            self.assertEqual(0, scan.main(
                ["--dry-run", "--cache-dir", self.dir]))
        self.assertEqual(["P3"], [f["predicate"] for f in json.loads(
            out.getvalue())])

    def test_the_scan_is_suppressed_inside_its_own_send(self):
        called = []
        scan.after_event(self.dir, {scan.SUPPRESS: "1"},
                         run=lambda *a: called.append(a))
        self.assertEqual([], called)

    def test_the_hook_runs_the_scan_otherwise(self):
        called = []
        scan.after_event(self.dir, {}, run=lambda *a: called.append(a))
        self.assertEqual(1, len(called))

    def test_a_scan_that_fails_never_fails_the_event(self):
        def boom(*a):
            raise RuntimeError("scan")
        scan.after_event(self.dir, {}, run=boom)  # does not raise


CLAIM = "A run is in flight; its completion will wake me."


class ClaimedRunTest(Fixture):
    """P7: the turn's result claims a run in flight and nothing runs."""

    LANE = "/lane/9"

    def claiming(self, text=CLAIM, unread=()):
        return self.foreman(unread=unread, lane=self.LANE,
                            events=[{"type": "result", "result": text}])

    def test_a_claim_with_nothing_running_is_a_finding(self):
        state = self.claiming()
        [f] = self.found([drainer(10, state), claude(11, 10)], "P7")
        self.assertEqual(("foreman-9", "foreman-9"), (f.foreman, f.owner))
        self.assertIsNone(f.remedy)

    def test_a_claim_with_no_cli_and_no_drainer_is_a_finding(self):
        self.claiming()
        self.assertEqual(1, len(self.found([], "P7")))

    def test_a_child_of_the_cli_is_a_run(self):
        state = self.claiming()
        procs = [drainer(10, state), claude(11, 10), tool(12, 11)]
        self.assertEqual([], self.found(procs, "P7"))

    def test_an_orphan_working_in_the_lane_is_a_run(self):
        state = self.claiming()
        orphan = Proc(99, 1, 2003.0, ["bazel", "test"], cwd="/lane/9/x")
        procs = [drainer(10, state), claude(11, 10), orphan]
        self.assertEqual([], self.found(procs, "P7"))

    def test_the_cli_in_the_lane_is_not_a_run(self):
        state = self.claiming()
        cli = Proc(11, 10, 2001.0, ["claude", "-p"], cwd="/lane/9")
        self.assertEqual(1, len(self.found([drainer(10, state), cli],
                                           "P7")))

    def test_a_lane_spelled_through_a_symlink_matches_the_real_cwd(self):
        real = os.path.join(self.dir, "real")
        os.makedirs(real)
        link = os.path.join(self.dir, "link")
        os.symlink(real, link)
        state = self.foreman(events=[{"type": "result", "result": CLAIM}],
                             lane=link)
        procs = [drainer(10, state), claude(11, 10),
                 Proc(40, 1, 2003.0, ["make"], real)]
        self.assertEqual([], self.found(procs, "P7"))

    def test_a_process_of_another_lane_is_not_a_run(self):
        state = self.claiming()
        other = Proc(99, 1, 2003.0, ["bazel", "test"], cwd="/lane/90")
        self.assertEqual(1, len(self.found([drainer(10, state), other],
                                           "P7")))

    def test_a_result_without_a_claim_is_not_a_finding(self):
        state = self.claiming("Done. The queue is empty.")
        self.assertEqual([], self.found([drainer(10, state)], "P7"))

    def test_unread_messages_belong_to_p1_and_p3(self):
        state = self.claiming(unread=[1])
        self.assertEqual([], self.found([drainer(10, state)], "P7"))

    def test_an_interactive_session_is_skipped(self):
        self.foreman(name="foreman-15", mode="interactive", lane=self.LANE,
                     events=[{"type": "result", "result": CLAIM}])
        self.assertEqual([], self.found([], "P7"))


class VerifiedKillTest(unittest.TestCase):

    def run_kill(self, procs, proc=None):
        killed = []
        error = None
        try:
            scan.verified_kill(proc or claude(11, 10), lambda: procs,
                               killed.append)
        except OSError as e:
            error = e
        return killed, error

    def test_the_cli_seen_is_killed(self):
        killed, error = self.run_kill([drainer(10, "/s"), claude(11, 10)])
        self.assertEqual(([11], None), (killed, error))

    def test_a_reused_pid_is_not_killed(self):
        killed, error = self.run_kill([drainer(10, "/s"),
                                       tool(11, 10, ["sleep", "9"])])
        self.assertEqual([], killed)
        self.assertIsNotNone(error)

    def test_a_pid_reused_as_another_drainers_cli_is_not_killed(self):
        # Foreman A's CLI exited; foreman B's drainer started a new CLI
        # under the same pid, with a later start time and another parent.
        procs = [drainer(10, "/a"), drainer(20, "/b"),
                 claude(11, 20, start=2500.0)]
        killed, error = self.run_kill(procs)
        self.assertEqual([], killed)
        self.assertIsNotNone(error)

    def test_a_cli_with_a_child_now_is_not_killed(self):
        procs = [drainer(10, "/s"), claude(11, 10), tool(12, 11)]
        killed, error = self.run_kill(procs)
        self.assertEqual([], killed)
        self.assertIsNotNone(error)

    def test_the_raw_start_ticks_decide_not_the_derived_time(self):
        # btime can move between two reads of /proc; the ticks cannot.
        seen = claude(11, 10)._replace(ticks=777)
        killed, error = self.run_kill([drainer(10, "/s"), claude(11, 10)],
                                      seen)
        self.assertEqual([], killed)
        self.assertIsNotNone(error)

    def test_one_snapshot_of_the_process_table_decides(self):
        reads = []

        def read():
            reads.append(1)
            return [drainer(10, "/s"), claude(11, 10)]

        scan.verified_kill(claude(11, 10), read, lambda pid: None)
        self.assertEqual(1, len(reads))

    def test_a_gone_pid_is_not_killed(self):
        killed, error = self.run_kill([drainer(10, "/s")])
        self.assertEqual([], killed)
        self.assertIsNotNone(error)


class RealKillTest(unittest.TestCase):
    """kill_pidfd and read_procs on a real process: a child whose argv[0]
    is `claude`. It needs /proc and pidfd_open, not root."""

    def spawn(self):
        child = subprocess.Popen(
            ["bash", "-c", "exec -a claude sleep 100"])
        self.addCleanup(child.wait)
        self.addCleanup(child.kill)
        # The exec that sets argv[0] gives no signal; /proc shows it only
        # once it has happened, and 1000 tries of 10 ms bound the wait.
        for _ in range(1000):
            seen = {p.pid: p for p in scan.read_procs()}.get(child.pid)
            if seen and scan.is_cli(seen):
                return child, seen
            time.sleep(0.01)
        self.fail("the child never became claude")

    def test_the_cli_seen_gets_sigterm(self):
        child, seen = self.spawn()
        scan.kill_pidfd(seen)
        self.assertEqual(-signal.SIGTERM, child.wait(timeout=10))

    def test_a_seen_with_another_start_is_not_signalled(self):
        child, seen = self.spawn()
        with self.assertRaises(OSError):
            scan.kill_pidfd(seen._replace(ticks=seen.ticks + 1))
        self.assertIsNone(child.poll())


if __name__ == "__main__":
    unittest.main()
