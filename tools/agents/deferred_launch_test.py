# SPDX-License-Identifier: MIT
"""Tests for deferred_launch.py: records, the sweep, cancel."""

import io
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import deferred_launch

NOW = 1_000_000


class DeferredLaunchTest(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = os.path.join(temp.name, "deferred")
        self.started = []
        self.told = []

    def defer(self, entries=("agy/gemini-3",), at=NOW, **kwargs):
        kwargs.setdefault("entry_gone", lambda e: False)
        return deferred_launch.defer(
            self.dir, ["foreman.py", "--model", "m"], "/lane", entries,
            "pool over its line", ["wake", "STATE"], at, **kwargs)

    def sweep(self, now=NOW + 10, gone=()):
        return deferred_launch.sweep(
            self.dir, now, lambda e: e in gone, self.started.append,
            lambda rec, message: self.told.append((rec["id"], message)))

    def test_a_deferred_launch_is_recorded_whole(self):
        ident = self.defer()

        (rec,) = deferred_launch.load(self.dir)

        self.assertEqual(rec["id"], ident)
        self.assertEqual(rec["argv"], ["foreman.py", "--model", "m"])
        self.assertEqual(rec["pools"], ["agy"])
        self.assertEqual(rec["notify"], ["wake", "STATE"])
        self.assertEqual(rec["reason"], "pool over its line")

    def test_a_record_does_not_expire(self):
        self.defer()

        self.sweep(now=NOW + 400 * 24 * 3600)

        self.assertEqual(len(self.started), 1)
        self.assertEqual(len(deferred_launch.load(self.dir)), 1)

    def test_the_oldest_record_of_a_pool_starts_first_and_one_per_sweep(self):
        late = self.defer(at=NOW + 5)
        early = self.defer(at=NOW)

        result = self.sweep()

        self.assertEqual(result, [(early, "tried"), (late, "waits")])
        self.assertEqual([r["id"] for r in self.started], [early])

    def test_a_class_1_launch_goes_before_an_older_launch_of_class_3(self):
        # foreman-23 is Kleinrock (class 3), foreman-13 Knuth (class 1).
        late = self.defer(at=NOW + 5, environ={
            "DCFS_DISPATCHER_STATE": "/s/foreman-13.session.json"})
        early = self.defer(at=NOW, environ={
            "DCFS_DISPATCHER_STATE": "/s/foreman-23.session.json"})

        result = self.sweep()

        self.assertEqual(result, [(late, "tried"), (early, "waits")])

    def test_a_launch_has_the_class_it_inherited_from_its_sender(self):
        # A class-3 coordinator's (Kleinrock's) launch for Gray's GATE runs as
        # Gray (Main, 2026-11-10, msg 272); the record keeps the name it
        # inherited. The other launch is class 3 and inherits nothing.
        environ = {"DCFS_DISPATCHER_STATE": "/s/foreman-23.session.json",
                   "DCFS_COORDINATOR": "gray", "PATH": "/bin",
                   "DCFS_WORK_CLAIMS": '[{"owner":"worker","priority":1}]',
                   "DCFS_TURN_RESERVATION": "turn-identity"}
        late = self.defer(at=NOW + 5, environ=environ)
        early = self.defer(at=NOW, environ={
            "DCFS_DISPATCHER_STATE": "/s/foreman-11.session.json"})

        (rec,) = [r for r in deferred_launch.load(self.dir)
                  if r["id"] == late]
        self.assertEqual(rec["env"]["DCFS_COORDINATOR"], "gray")
        self.assertEqual(rec["env"]["DCFS_WORK_CLAIMS"],
                         environ["DCFS_WORK_CLAIMS"])
        self.assertEqual(rec["env"]["DCFS_TURN_RESERVATION"], "turn-identity")
        self.assertEqual(deferred_launch.launcher_class(rec), 1)
        self.assertEqual(self.sweep(),
                         [(late, "tried"), (early, "waits")])

    def test_a_launch_of_hamming_with_nothing_inherited_is_class_1(self):
        self.assertEqual(deferred_launch.launcher_class(
            {"env": {"DCFS_DISPATCHER_STATE":
                     "/s/foreman-26.session.json"}}), 1)

    def test_the_class_of_a_launch_is_its_launchers(self):
        for state, want in (("foreman-13", 1), ("foreman-5", 2),
                            ("foreman-23", 3), ("somebody", 3), (None, 3)):
            env = ({} if state is None else {
                "DCFS_DISPATCHER_STATE": "/s/%s.session.json" % state})
            self.assertEqual(
                deferred_launch.launcher_class({"env": env}), want, state)

    def test_launches_of_one_class_keep_the_oldest_first(self):
        late = self.defer(at=NOW + 5)
        early = self.defer(at=NOW)

        self.assertEqual(self.sweep(), [(early, "tried"), (late, "waits")])

    def test_records_of_other_pools_each_start(self):
        self.defer(entries=("agy/gemini-3",))
        self.defer(entries=("opencode-go/glm",), at=NOW + 1)

        self.sweep()

        self.assertEqual(len(self.started), 2)

    def test_not_before_holds_a_record(self):
        ident = self.defer(not_before=NOW + 100)

        self.assertEqual(self.sweep(now=NOW + 10), [(ident, "not yet")])
        self.assertEqual(self.started, [])
        self.assertEqual(self.sweep(now=NOW + 100), [(ident, "tried")])

    def test_an_entry_that_left_the_chains_ends_the_record_and_tells(self):
        ident = self.defer()

        result = self.sweep(gone=("agy/gemini-3",))

        self.assertEqual(result, [(ident, "ended")])
        self.assertEqual(deferred_launch.load(self.dir), [])
        self.assertEqual(self.started, [])
        self.assertIn("agy/gemini-3", self.told[0][1])

    def test_an_explicit_entry_waits_though_it_is_on_no_chain(self):
        # A model named outright (a screen's) was never the chains' choice,
        # so their retiring it cannot end the wait; cancel does (Main msg
        # 615). c3-cf-glm-4.7-flash s05 lost its record so on 2026-11-10.
        ident = self.defer(entries=("cloudflare-workers-ai/@cf/m",),
                           entry_gone=lambda e: True)

        result = self.sweep(gone=("cloudflare-workers-ai/@cf/m",))

        self.assertEqual(result, [(ident, "tried")])
        self.assertEqual(self.told, [])

    def test_an_unreadable_chain_file_keeps_the_chain_rule_and_says_so(self):
        err = io.StringIO()
        with tempfile.TemporaryDirectory() as home:
            chains = os.path.join(home, "chains.toml")
            with open(chains, "w", encoding="utf-8") as f:
                f.write("[[[\n")
            ident = deferred_launch.defer(
                self.dir, ["foreman.py"], "/lane", ["agy/gemini-3"], "full",
                [], NOW, environ={"HOME": home, "DCFS_MODEL_CHAINS": chains},
                err=err)

        (rec,) = deferred_launch.load(self.dir)
        self.assertIsNone(rec["sources"])
        self.assertIn("cannot read chain file", err.getvalue())
        self.assertEqual(self.sweep(gone=("agy/gemini-3",)),
                         [(ident, "ended")])

    def test_a_fault_that_is_not_the_chain_file_is_not_swallowed(self):
        class Fault(Exception):
            pass

        def broken(entry):
            raise Fault(entry)

        with self.assertRaises(Fault):
            self.defer(entry_gone=broken)

    def test_the_sources_are_read_from_the_chains_when_deferring(self):
        with tempfile.TemporaryDirectory() as home:
            chains = os.path.join(home, "chains.toml")
            with open(chains, "w", encoding="utf-8") as f:
                f.write('[providers]\nyubaba = "local"\n'
                        '[dcfs-mechanical]\nmodels = ["yubaba/q#medium"]\n')
            deferred_launch.defer(
                self.dir, ["foreman.py"], "/lane",
                ["yubaba/q#medium", "cloudflare-workers-ai/@cf/m"], "full",
                [], NOW, environ={"HOME": home, "DCFS_MODEL_CHAINS": chains})

        (rec,) = deferred_launch.load(self.dir)
        self.assertEqual(rec["sources"], {
            "yubaba/q#medium": "chain",
            "cloudflare-workers-ai/@cf/m": "explicit"})

    def test_cancel_removes_the_record_and_tells(self):
        ident = self.defer()
        told = []

        code = deferred_launch.main(
            ["--dir", self.dir, "cancel", ident], out=io.StringIO(),
            err=io.StringIO(), tell=lambda rec, msg: told.append(msg))

        self.assertEqual(code, 0)
        self.assertEqual(deferred_launch.load(self.dir), [])
        self.assertIn("cancelled", told[0])

    def test_cancel_of_an_unknown_id_fails(self):
        err = io.StringIO()

        code = deferred_launch.main(["--dir", self.dir, "cancel", "nope"],
                                    out=io.StringIO(), err=err)

        self.assertEqual(code, 1)
        self.assertIn("nope", err.getvalue())

    def test_a_file_that_is_not_a_record_is_skipped(self):
        self.defer()
        with open(os.path.join(self.dir, "junk.json"), "w") as f:
            f.write("{")

        self.assertEqual(len(deferred_launch.load(self.dir)), 1)

    def test_a_record_just_tried_is_not_started_again(self):
        ident = self.defer()
        self.sweep(now=NOW + 10)

        result = self.sweep(now=NOW + 20)

        self.assertEqual(result, [(ident, "claimed")])
        self.assertEqual(len(self.started), 1)
        result = self.sweep(now=NOW + 10 + deferred_launch.CLAIM_SECONDS)
        self.assertEqual(result, [(ident, "tried")])
        self.assertEqual(len(self.started), 2)

    def test_a_claimed_record_still_holds_its_pool(self):
        first = self.defer()
        second = self.defer(at=NOW + 1)
        self.sweep(now=NOW + 10)
        self.started.clear()

        result = self.sweep(now=NOW + 20)

        self.assertEqual(result, [(first, "claimed"), (second, "waits")])

    def test_the_sweep_runs_with_no_chains_flag(self):
        # The default chain file is HOME's, over the seed.
        with tempfile.TemporaryDirectory() as home, mock.patch.dict(
                os.environ, {"HOME": home}):
            self.defer(entries=("max/claude-haiku-5-5",))
            out = io.StringIO()

            code = deferred_launch.main(
                ["--dir", self.dir, "sweep"], out=out, err=io.StringIO(),
                clock=lambda: NOW + 10, start=self.started.append,
                tell=lambda rec, msg: None)

        self.assertEqual(code, 0)
        self.assertIn("tried", out.getvalue())

    def test_the_sweep_runs_as_the_timer_runs_it(self):
        # `python3 -I deferred_launch.py ...` leaves the script's directory
        # off sys.path: the sweep of the timer died on `import model_chain`
        # (Main, 2026-11-10).
        with tempfile.TemporaryDirectory() as home:
            done = subprocess.run(
                [sys.executable, "-I", deferred_launch.__file__,
                 "--dir", os.path.join(home, "deferred"), "sweep"],
                env={"HOME": home, "PATH": os.environ["PATH"]},
                capture_output=True, text=True, timeout=60, check=False)

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertNotIn("ModuleNotFoundError", done.stderr)

    def test_an_entry_with_an_effort_variant_in_the_chains_is_not_gone(self):
        with tempfile.TemporaryDirectory() as home:
            gone = deferred_launch.chain_entry_gone(
                environ={"HOME": home})

        # The seed lists max/claude-haiku-5-5#low; a run's entry has no
        # #effort.
        self.assertFalse(gone("max/claude-haiku-5-5"))
        self.assertTrue(gone("max/claude-no-such-model"))

    def test_start_again_detaches_and_restores_the_launchers_environment(self):
        calls = []
        rec = {"id": "dl-1", "argv": ["foreman.py", "x"], "cwd": "/lane",
               "env": {"DCFS_DISPATCHER_STATE": "/state"}}

        deferred_launch.start_again(
            rec, popen=lambda *a, **k: calls.append((a, k)),
            environ={"HOME": "/h"})

        (argv,), kwargs = calls[0]
        self.assertEqual(argv, ["foreman.py", "x", "--detach",
                                "--deferred-id", "dl-1"])
        self.assertEqual(kwargs["env"], {"HOME": "/h",
                                         "DCFS_DISPATCHER_STATE": "/state"})
        self.assertEqual(kwargs["cwd"], "/lane")

    def test_the_sweeps_own_launcher_environment_does_not_leak_in(self):
        calls = []
        rec = {"id": "dl-1", "argv": ["foreman.py"], "env": {}}

        deferred_launch.start_again(
            rec, popen=lambda *a, **k: calls.append(k),
            environ={"HOME": "/h", "DCFS_DISPATCHER_STATE": "/unit",
                     "DCFS_DISPATCHER": "orchestrator"})

        self.assertEqual(calls[0]["env"], {"HOME": "/h"})

    def test_a_start_that_cannot_run_ends_the_record_and_tells(self):
        first = self.defer(entries=("agy/gemini-3",))
        second = self.defer(entries=("opencode-go/glm",), at=NOW + 1)

        def start(rec):
            if rec["id"] == first:
                raise FileNotFoundError("lane gone")
            self.started.append(rec)

        result = deferred_launch.sweep(
            self.dir, NOW + 10, lambda e: False, start,
            lambda rec, message: self.told.append((rec["id"], message)))

        self.assertEqual(result, [(first, "failed"), (second, "tried")])
        self.assertEqual([r["id"] for r in deferred_launch.load(self.dir)],
                         [second])
        self.assertIn("lane gone", self.told[0][1])

    def test_the_launchers_environment_is_kept_at_the_deferral(self):
        ident = deferred_launch.defer(
            self.dir, ["f"], "/lane", ["agy/m"], "full", [], NOW,
            environ={"DCFS_DISPATCHER_STATE": "/s", "PATH": "/bin"},
            entry_gone=lambda e: False)

        (rec,) = deferred_launch.load(self.dir)

        self.assertEqual(rec["id"], ident)
        self.assertEqual(rec["env"], {"DCFS_DISPATCHER_STATE": "/s"})

    def test_tell_launcher_runs_the_notify_command_with_the_message(self):
        calls = []

        deferred_launch.tell_launcher(
            {"notify": ["wake", "STATE"]}, "it ended",
            runner=lambda cmd, **k: calls.append(cmd))
        deferred_launch.tell_launcher(
            {"notify": []}, "nobody", runner=lambda cmd, **k: calls.append(1))

        self.assertEqual(calls, [["wake", "STATE", "it ended"]])

    def test_list_prints_each_record(self):
        ident = self.defer()
        out = io.StringIO()

        code = deferred_launch.main(["--dir", self.dir, "list"], out=out,
                                    err=io.StringIO())

        self.assertEqual(code, 0)
        self.assertIn(ident, out.getvalue())
        self.assertIn("pool over its line", out.getvalue())

    def test_a_record_refused_again_is_tried_at_the_next_sweep(self):
        ident = self.defer()
        self.sweep(now=NOW + 10)

        deferred_launch.update_reason(self.dir, ident, "still full", NOW + 15)

        self.assertEqual(self.sweep(now=NOW + 20), [(ident, "tried")])

    def test_update_reason_says_whether_the_record_existed(self):
        ident = self.defer()

        self.assertTrue(deferred_launch.update_reason(
            self.dir, ident, "x", NOW))
        self.assertFalse(deferred_launch.update_reason(
            self.dir, "dl-none", "x", NOW))

    def test_update_reason_keeps_the_record(self):
        ident = self.defer()

        deferred_launch.update_reason(self.dir, ident, "still full", NOW + 9)

        (rec,) = deferred_launch.load(self.dir)
        self.assertEqual(rec["reason"], "still full")
        self.assertEqual(rec["since"], NOW)


if __name__ == "__main__":
    unittest.main()
