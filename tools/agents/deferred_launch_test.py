# SPDX-License-Identifier: MIT
"""Tests for deferred_launch.py: records, the sweep, cancel."""

import fcntl
import io
import json
import os
import shlex
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock

import deferred_launch

NOW = 1_000_000
# An empty /proc for the sweeps through main (Hamming, Opus seat f971c 1):
# the host's own foreman jobs must not decide a test.
NO_PROC = None


def setUpModule():
    global NO_PROC
    proc = tempfile.TemporaryDirectory()
    unittest.addModuleCleanup(proc.cleanup)
    NO_PROC = proc.name


def fake_proc(root, pid, argv):
    """Writes a process `pid` running `argv` under the /proc at `root`."""
    os.makedirs(os.path.join(root, str(pid)))
    with open(os.path.join(root, str(pid), "cmdline"), "wb") as f:
        f.write(b"\0".join(a.encode() for a in argv) + b"\0")


def blocked_child(directory):
    """(argv, release): a command that blocks on a FIFO in `directory`
    until `release()` is called (a notify command or a wake that never
    ends while the sweep runs). Opening the FIFO to write waits for the
    child to open it to read (man 7 fifo: "opening the FIFO blocks until
    the other end is opened also"); closing it ends that read with
    end-of-file (man 7 pipe)."""
    fifo = os.path.join(directory, "release")
    os.makedirs(directory, exist_ok=True)
    os.mkfifo(fifo)
    argv = [sys.executable, "-c",
            "import sys; open(sys.argv[1]).read()", fifo]

    def release():
        with open(fifo, "w"):
            pass
    return argv, release


def chains_file(home, entries):
    """The chains file in `home` that lists `entries` under dcfs-mechanical,
    over the seed (the seed's chains list none of the tests' entries); empty
    when there is nothing to list, so that the seed stands."""
    path = os.path.join(home, "chains.toml")
    with open(path, "w", encoding="utf-8") as f:
        if entries:
            f.write("[dcfs-mechanical]\nmodels = [%s]\n" % ", ".join(
                '"%s"' % entry for entry in sorted(entries)))
    return path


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
        # The sweep runs through main, the production path: its chains file
        # lists the entries that are not gone (the seed's chains list none
        # of the tests'). The waiting set's starter is stubbed: it is
        # start_admitted's own path (F1100), which its tests cover, and the
        # real one would read the host's /proc (admission decide) here.
        entries = {e for rec in deferred_launch.load(self.dir)
                   for e in rec.get("entries", ())}
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        out = io.StringIO()
        with mock.patch.dict(os.environ, {"HOME": home.name}):
            status = deferred_launch.main(
                ["--dir", self.dir, "--chains",
                 chains_file(home.name, entries - set(gone)), "sweep"],
                out=out, err=io.StringIO(), clock=lambda: now,
                start=self.started.append,
                tell=lambda rec, message: self.told.append(
                    (rec["id"], message)),
                proc_root=NO_PROC, admit=lambda err: [])
        self.assertEqual(status, 0)
        return [tuple(line.split("\t", 1))
                for line in out.getvalue().splitlines()]

    def test_a_sweep_holds_the_folders_lock_while_it_starts_a_job(self):
        # Two sweeps (every run's end starts one, beside the refresh unit's)
        # must not both read a record before either claims it. The sweep
        # runs through main, the production path.
        self.defer(entry_gone=lambda e: True)
        held = []

        def start(rec):
            with open(os.path.join(self.dir, deferred_launch.LOCK),
                      "w") as other:
                try:
                    fcntl.flock(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError:
                    held.append(rec["id"])

        with tempfile.TemporaryDirectory() as home:
            with mock.patch.dict(os.environ, {"HOME": home}):
                status = deferred_launch.main(
                    ["--dir", self.dir, "sweep"], out=io.StringIO(),
                    err=io.StringIO(), clock=lambda: NOW + 10, start=start,
                    proc_root=NO_PROC, admit=lambda err: [])
        self.assertEqual(status, 0)
        self.assertEqual(len(held), 1)

    def test_a_cancel_holds_the_folders_lock_while_it_tells(self):
        # A cancel removes a record and tells its launcher; the folder's lock
        # must be held while it does (deferred_launch.main holds it across
        # the load, the removal and the tell), so a sweep cannot load and
        # claim the record in between.
        ident = self.defer()
        held = []

        def tell(rec, message):
            with open(os.path.join(self.dir, deferred_launch.LOCK),
                      "w") as other:
                try:
                    fcntl.flock(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError:
                    held.append(rec["id"])

        status = deferred_launch.main(
            ["--dir", self.dir, "cancel", ident], out=io.StringIO(),
            err=io.StringIO(), tell=tell)
        self.assertEqual(status, 0)
        self.assertEqual(held, [ident])

    def test_update_reason_waits_for_the_folders_lock(self):
        # A re-run refused again rewrites the record's reason (foreman's
        # refuse_capacity); the rewrite must not replace a record a sweep or
        # cancel has loaded, or put one back that they have ended, so it
        # holds the folder's lock (LOCK) over the load and the write and
        # waits for a sweep's.
        ident = self.defer()
        done = threading.Event()

        def rewrite():
            deferred_launch.update_reason(self.dir, ident, "again",
                                          NOW + 20)
            done.set()

        lock = open(os.path.join(self.dir, deferred_launch.LOCK), "a")
        self.addCleanup(lock.close)
        fcntl.flock(lock, fcntl.LOCK_EX)
        self.addCleanup(fcntl.flock, lock, fcntl.LOCK_UN)
        thread = threading.Thread(target=rewrite)
        thread.start()
        self.assertFalse(done.wait(1.0))
        self.assertEqual(deferred_launch.load(self.dir)[0]["reason"],
                         "pool over its line")
        fcntl.flock(lock, fcntl.LOCK_UN)
        self.assertTrue(done.wait(10))
        thread.join()
        self.assertEqual(deferred_launch.load(self.dir)[0]["reason"],
                         "again")

    def test_remove_waits_for_the_folders_lock(self):
        # A record ends on an event (a cancel, a sweep's end of it, a
        # re-run that passes every check); the removal must not race a
        # sweep's load of the same record, or the sweep's claim of it
        # (tried_at) would put the record back, so the removal holds the
        # folder's lock (LOCK) and waits for a sweep's.
        ident = self.defer()
        done = threading.Event()

        def drop():
            deferred_launch.remove(self.dir, ident)
            done.set()

        lock = open(os.path.join(self.dir, deferred_launch.LOCK), "a")
        self.addCleanup(lock.close)
        fcntl.flock(lock, fcntl.LOCK_EX)
        self.addCleanup(fcntl.flock, lock, fcntl.LOCK_UN)
        thread = threading.Thread(target=drop)
        thread.start()
        self.assertFalse(done.wait(1.0))
        self.assertTrue(os.path.exists(
            deferred_launch.record_path(self.dir, ident)))
        fcntl.flock(lock, fcntl.LOCK_UN)
        self.assertTrue(done.wait(10))
        thread.join()
        self.assertFalse(os.path.exists(
            deferred_launch.record_path(self.dir, ident)))

    def test_two_sweeps_over_one_record_start_it_once(self):
        # The sweeps run through main, the production path; HOME is patched
        # once around both threads, as patch.dict is not thread-safe.
        ident = self.defer(entry_gone=lambda e: True)
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        started = []
        results = []

        def run():
            out = io.StringIO()
            status = deferred_launch.main(
                ["--dir", self.dir, "sweep"], out=out, err=io.StringIO(),
                clock=lambda: NOW + 10, start=started.append,
                proc_root=NO_PROC, admit=lambda err: [])
            results.append((status, out.getvalue()))

        with mock.patch.dict(os.environ, {"HOME": home.name}):
            threads = [threading.Thread(target=run) for _ in range(2)]
            for thread in threads:
                thread.start()
            for thread in threads:
                thread.join()

        for status, _ in results:
            self.assertEqual(status, 0)
        self.assertEqual(len(started), 1)
        # Each sweep said of the record: one started it, the other saw it
        # claimed.
        whats = []
        for _, out in results:
            for line in out.splitlines():
                record, what = line.split("\t", 1)
                if record == ident:
                    whats.append(what)
        self.assertEqual(sorted(whats), ["claimed", "tried"])

    def test_a_sweep_of_a_missing_folder_starts_nothing(self):
        # The sweep runs through main, the production path: with no record
        # and no running job it tells of nothing and starts nothing, and
        # the folder's lock tolerates a missing folder (nothing is locked
        # then), so the sweep does not make one.
        with tempfile.TemporaryDirectory() as home:
            with mock.patch.dict(os.environ, {"HOME": home}):
                status = deferred_launch.main(
                    ["--dir", self.dir, "sweep"], out=io.StringIO(),
                    err=io.StringIO(), clock=lambda: NOW + 10,
                    start=self.started.append, proc_root=NO_PROC,
                    admit=lambda err: [])
        self.assertEqual(status, 0)
        self.assertEqual(self.started, [])
        self.assertFalse(os.path.exists(self.dir))

    def test_a_deferred_launch_is_recorded_whole(self):
        ident = self.defer()

        (rec,) = deferred_launch.load(self.dir)

        self.assertEqual(rec["id"], ident)
        self.assertEqual(rec["argv"], ["foreman.py", "--model", "m"])
        self.assertEqual(rec["pools"], ["agy"])
        self.assertEqual(rec["notify"], ["wake", "STATE"])
        self.assertEqual(rec["reason"], "pool over its line")

    def test_a_record_keeps_the_step_and_parent_of_its_run(self):
        self.defer(step="F972", parent="F1000-decide2")

        (rec,) = deferred_launch.load(self.dir)

        self.assertEqual((rec["step"], rec["parent"]),
                         ("F972", "F1000-decide2"))

    def test_a_record_does_not_expire(self):
        self.defer()

        self.sweep(now=NOW + 400 * 24 * 3600)

        self.assertEqual(len(self.started), 1)
        self.assertEqual(len(deferred_launch.load(self.dir)), 1)

    def test_a_model_less_role_can_repick_after_its_worker_leaves(self):
        for role_flag in (["--role", "dcfs-mechanical"],
                          ["--role=dcfs-mechanical"]):
            with self.subTest(role_flag=role_flag):
                worker, reviewer = "agy/old", "max/reviewer"
                ident = deferred_launch.defer(
                    self.dir, ["foreman.py", *role_flag], "/lane",
                    [worker, reviewer], "full", [], NOW,
                    entry_gone=lambda e: False)
                self.assertEqual(self.sweep(gone=[worker]), [(ident, "tried")])
                self.assertEqual(self.told, [])
                deferred_launch.remove(self.dir, ident)

    def test_a_model_less_orchestrator_repicks_its_default_reviewer(self):
        worker = "agy/old"
        ident = deferred_launch.defer(
            self.dir, ["foreman.py", "--role", "dcfs-mechanical"], "/lane",
            [worker, worker], "full", [], NOW, entry_gone=lambda e: False)
        self.assertEqual(self.sweep(gone=[worker]), [(ident, "tried")])
        self.assertEqual(self.told, [])
        self.assertEqual([r["id"] for r in self.started], [ident])

    def test_an_explicit_reviewer_matching_the_worker_still_must_be_listed(
            self):
        worker = "agy/old"
        ident = deferred_launch.defer(
            self.dir, ["foreman.py", "--role", "dcfs-mechanical",
                       "--review-model=" + worker], "/lane",
            [worker, worker], "full", [], NOW, entry_gone=lambda e: False)
        self.assertEqual(self.sweep(gone=[worker]), [(ident, "ended")])

    def test_a_model_less_role_still_requires_its_explicit_reviewer(self):
        ident = deferred_launch.defer(
            self.dir, ["foreman.py", "--role", "dcfs-mechanical"], "/lane",
            ["agy/old", "max/reviewer"], "full", [], NOW,
            entry_gone=lambda e: False)
        self.assertEqual(self.sweep(gone=["max/reviewer"]), [(ident, "ended")])

    def test_a_claude_review_backend_pins_haiku_even_when_worker_matches(self):
        worker = "max/haiku"
        ident = deferred_launch.defer(
            self.dir, ["foreman.py", "--role", "dcfs-protocol",
                       "--review-backend", "claude"], "/lane",
            [worker, worker], "full", [], NOW, entry_gone=lambda e: False)
        self.assertEqual(self.sweep(gone=[worker]), [(ident, "ended")])
        self.assertEqual(self.started, [])
        self.assertEqual(deferred_launch.load(self.dir), [])
        self.assertEqual(len(self.told), 1)
        self.assertIn(worker, self.told[0][1])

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
                tell=lambda rec, msg: None, proc_root=NO_PROC)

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

    def test_restart_flags_precede_the_saved_separator_and_positionals(self):
        calls = []
        argv = ["foreman.py", "s", "/lane", "--role", "dcfs-mechanical",
                "--", "--model", "prompt.md"]
        rec = {"id": "dl-1", "argv": argv}
        deferred_launch.start_again(
            rec, popen=lambda command, **kw: calls.append(command), environ={})
        self.assertEqual(calls, [argv[:-3] + ["--detach", "--deferred-id",
                                             "dl-1"] + argv[-3:]])
        self.assertEqual(rec["argv"], argv)

    def test_the_sweeps_own_launcher_environment_does_not_leak_in(self):
        calls = []
        rec = {"id": "dl-1", "argv": ["foreman.py"], "env": {}}

        deferred_launch.start_again(
            rec, popen=lambda *a, **k: calls.append(k),
            environ={"HOME": "/h", "DCFS_DISPATCHER_STATE": "/unit",
                     "DCFS_DISPATCHER": "orchestrator"})

        self.assertEqual(calls[0]["env"], {"HOME": "/h"})

    def test_a_start_that_cannot_run_ends_the_record_and_tells(self):
        # The sweep runs through main, the production path.
        first = self.defer(entries=("agy/gemini-3",))
        second = self.defer(entries=("opencode-go/glm",), at=NOW + 1)

        def start(rec):
            if rec["id"] == first:
                raise FileNotFoundError("lane gone")
            self.started.append(rec)

        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        out = io.StringIO()
        with mock.patch.dict(os.environ, {"HOME": home.name}):
            status = deferred_launch.main(
                ["--dir", self.dir, "--chains",
                 chains_file(home.name, ("agy/gemini-3", "opencode-go/glm")),
                 "sweep"],
                out=out, err=io.StringIO(), clock=lambda: NOW + 10,
                start=start,
                tell=lambda rec, message: self.told.append(
                    (rec["id"], message)),
                proc_root=NO_PROC, admit=lambda err: [])
        self.assertEqual(status, 0)
        result = [tuple(line.split("\t", 1))
                  for line in out.getvalue().splitlines()]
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
        # Main 657: the notify command is started detached and not waited
        # for, as start_again starts a run; its result was never read.
        argv, release = blocked_child(self.dir)
        started = []

        def runner(cmd, **kwargs):
            started.append((cmd, kwargs, subprocess.Popen(
                cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL)))
            return started[-1][2]

        def reap():
            for _, _, child in started:
                if child.poll() is None:
                    release()
                child.wait()
        self.addCleanup(reap)

        deferred_launch.tell_launcher(
            {"notify": argv}, "it ended", runner=runner)
        deferred_launch.tell_launcher({"notify": []}, "nobody", runner=runner)

        (cmd, kwargs, child), = started
        self.assertEqual(cmd, argv + ["it ended"])
        self.assertNotIn("timeout", kwargs)
        self.assertTrue(kwargs.get("start_new_session"))
        for stream in ("stdin", "stdout", "stderr"):
            self.assertEqual(kwargs.get(stream), subprocess.DEVNULL, stream)
        # It returned while the command still runs.
        self.assertIsNone(child.poll())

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

    def test_update_reason_keeps_chain_sources_after_removal(self):
        entry = "agy/gemini-3"
        ident = self.defer([entry])
        with mock.patch.object(deferred_launch, "chain_entry_gone",
                               return_value=lambda e: True):
            deferred_launch.update_reason(
                self.dir, ident, "full", NOW + 1, entries=[entry])
        (rec,) = deferred_launch.load(self.dir)
        self.assertEqual(rec["sources"], {entry: "chain"})
        self.assertEqual(self.sweep(gone=[entry]), [(ident, "ended")])

    def test_update_reason_keeps_explicit_sources_when_chains_unreadable(self):
        entry = "nvidia/explicit"
        ident = self.defer([entry], entry_gone=lambda e: True)
        with mock.patch.object(
                deferred_launch, "chain_entry_gone",
                side_effect=deferred_launch.model_chain.ChainError("bad")):
            deferred_launch.update_reason(
                self.dir, ident, "full", NOW + 1, entries=[entry])
        (rec,) = deferred_launch.load(self.dir)
        self.assertEqual(rec["sources"], {entry: "explicit"})
        self.assertEqual(self.sweep(gone=[entry]), [(ident, "tried")])

    def test_update_reason_keeps_unknown_sources_without_new_entries(self):
        ident = self.defer()
        (rec,) = deferred_launch.load(self.dir)
        rec["sources"] = None
        deferred_launch.write(self.dir, rec)
        deferred_launch.update_reason(
            self.dir, ident, "full", NOW + 1, entries=rec["entries"])
        (rec,) = deferred_launch.load(self.dir)
        self.assertIsNone(rec["sources"])

    def test_update_reason_reads_only_new_entry_sources(self):
        old, new = "nvidia/explicit", "agy/new"
        ident = self.defer([old], entry_gone=lambda e: True)
        with mock.patch.object(deferred_launch, "chain_entry_gone",
                               return_value=lambda e: False):
            deferred_launch.update_reason(
                self.dir, ident, "full", NOW + 1, entries=[new, old])
        (rec,) = deferred_launch.load(self.dir)
        self.assertEqual(rec["sources"], {new: "chain", old: "explicit"})

    def test_update_reason_keeps_the_record(self):
        ident = self.defer()

        deferred_launch.update_reason(self.dir, ident, "still full", NOW + 9)

        (rec,) = deferred_launch.load(self.dir)
        self.assertEqual(rec["reason"], "still full")
        self.assertEqual(rec["since"], NOW)


AGY_POOLS = [
    {"name": "Gemini week", "kind": "weekly", "meter": "agy",
     "routes": ["agy/gemini"]},
    {"name": "Gemini five-hour", "kind": "session", "meter": "agy",
     "routes": ["agy/gemini"]},
    {"name": "agy Claude/GPT week", "kind": "weekly", "meter": "agy",
     "routes": ["agy/claude", "agy/gpt"]},
    {"name": "Claude week", "kind": "weekly", "meter": "claude_usage",
     "providers": ["claude"]},
]
OPUS = "agy/claude-opus-5-5-high"
FLASH = "agy/gemini-3.8-flash"
CARBON = "agy/gemini-4-carbon-high"
WEEK_END = "2026-11-20T10:47:50Z"
BNOW = 1_794_720_600  # 2026-11-15T05:30:00Z, after the readings below


def reading(pool, used, when="2026-11-15T05:00:00Z", resets=WEEK_END):
    return {"pool": pool, "when": when, "used_pct": used, "resets": resets}


class BucketTest(unittest.TestCase):
    """F974 (Main 451): a sweep's turn is the quota bucket's, the pools
    admission charges the entry to, not the provider's; and a head refused
    with its buckets unchanged since does not take the turn."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = os.path.join(temp.name, "deferred")
        self.started = []
        self.history = [reading("agy Claude/GPT week", 100),
                        reading("Gemini week", 66),
                        reading("Gemini five-hour", 0,
                                resets="2026-11-15T09:58:37Z")]
        self.ledger = {"reservations": {}}

    def defer(self, entry, at=BNOW, environ=None):
        return deferred_launch.defer(
            self.dir, ["foreman.py", "--model", entry], "/lane", [entry],
            "admission: pool over its line", [], at,
            entry_gone=lambda e: False, environ=environ)

    def state(self, keys, now):
        return deferred_launch.bucket_state(
            keys, AGY_POOLS, self.history, self.ledger, now)

    def sweep(self, now=BNOW + 10):
        # The sweep runs through main, the production path: admission's
        # pools file (DCFS_POOLS) and its history and ledger under HOME.
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        entries = {e for rec in deferred_launch.load(self.dir)
                   for e in rec.get("entries", ())}
        pools = os.path.join(home.name, "pools.toml")
        with open(pools, "w", encoding="utf-8") as f:
            for pool in AGY_POOLS:
                f.write("[[pool]]\n")
                for key, value in pool.items():
                    if isinstance(value, list):
                        f.write("%s = [%s]\n" % (key, ", ".join(
                            '"%s"' % item for item in value)))
                    else:
                        f.write('%s = "%s"\n' % (key, value))
        history = os.path.join(home.name, ".cache", "dcfs-dashboard",
                               "pools_history.json")
        os.makedirs(os.path.dirname(history))
        with open(history, "w", encoding="utf-8") as f:
            json.dump(self.history, f)
        ledger = os.path.join(home.name, ".cache", "dcfs",
                              "admission_reservations.json")
        os.makedirs(os.path.dirname(ledger))
        with open(ledger, "w", encoding="utf-8") as f:
            json.dump(self.ledger, f)
        out = io.StringIO()
        with mock.patch.dict(os.environ, {
                "HOME": home.name, "DCFS_POOLS": pools}):
            status = deferred_launch.main(
                ["--dir", self.dir, "--chains",
                 chains_file(home.name, entries), "sweep"],
                out=out, err=io.StringIO(), clock=lambda: now,
                start=self.started.append,
                tell=lambda rec, message: None, proc_root=NO_PROC,
                admit=lambda err: [])
        self.assertEqual(status, 0)
        return [tuple(line.split("\t", 1))
                for line in out.getvalue().splitlines()]

    def refuse(self, ident, now):
        deferred_launch.update_reason(
            self.dir, ident, "admission: agy Claude/GPT week is used up", now)

    def test_a_head_in_an_exhausted_bucket_does_not_hold_another_bucket(self):
        # Main 451's red: an agy Opus head (Claude/GPT week used up) and a
        # Flash launch behind it share the provider agy, so today the Flash
        # launch waits a sweep for every try of the head.
        head = self.defer(OPUS, at=BNOW)
        flash = self.defer(FLASH, at=BNOW + 1)

        self.assertEqual(self.sweep(), [(head, "tried"), (flash, "tried")])

    def test_entries_that_draw_one_pool_share_its_turn(self):
        # Flash and Carbon both draw agy's Gemini pools: one start a sweep.
        flash = self.defer(FLASH, at=BNOW)
        carbon = self.defer(CARBON, at=BNOW + 1)

        self.assertEqual(self.sweep(), [(flash, "tried"), (carbon, "waits")])

    def test_an_entry_no_pool_charges_keeps_its_providers_turn(self):
        first = self.defer("nvidia/glm", at=BNOW)
        second = self.defer("nvidia/kimi", at=BNOW + 1)
        flash = self.defer(FLASH, at=BNOW + 2)

        self.assertEqual(self.sweep(), [
            (first, "tried"), (second, "waits"), (flash, "tried")])

    def test_a_head_refused_with_its_buckets_unchanged_gives_up_the_turn(self):
        # Main 451: the same refused head was tried 24 times in a row and
        # took its bucket's only turn each time.
        head = self.defer(OPUS, at=BNOW)
        self.sweep(now=BNOW + 10)
        self.refuse(head, BNOW + 20)
        behind = self.defer("agy/gpt-6", at=BNOW + 30)
        self.history.append(reading("agy Claude/GPT week", 100,
                                    when="2026-11-15T05:15:00Z"))

        self.assertEqual(dict(self.sweep(now=BNOW + 900)),
                         {head: "unchanged", behind: "tried"})

    def test_a_refused_head_alone_in_its_bucket_is_still_tried(self):
        # The turn is nobody else's, and a paced pool's line moves with
        # time alone (admission.budget_refusal), so the head is not held.
        head = self.defer(OPUS, at=BNOW)
        self.sweep(now=BNOW + 10)
        self.refuse(head, BNOW + 20)

        self.assertEqual(self.sweep(now=BNOW + 900), [(head, "tried")])

    def refused_head_and_one_behind(self):
        head = self.defer(OPUS, at=BNOW)
        self.sweep(now=BNOW + 10)
        self.refuse(head, BNOW + 20)
        return head, self.defer("agy/gpt-6", at=BNOW + 30)

    def test_a_refused_head_is_tried_again_when_its_bucket_changes(self):
        head, behind = self.refused_head_and_one_behind()
        self.history.append(reading("agy Claude/GPT week", 40,
                                    when="2026-11-15T05:15:00Z"))

        self.assertEqual(self.sweep(now=BNOW + 900),
                         [(head, "tried"), (behind, "waits")])

    def test_a_refused_head_is_tried_again_when_a_reservation_moves(self):
        head, behind = self.refused_head_and_one_behind()
        self.ledger["reservations"]["r1"] = {
            "owner": "x", "provider": "agy",
            "created_at": "2026-11-15T05:00:00Z",
            "charges": {"agy Claude/GPT week": {
                "points": 3, "window_end": WEEK_END}}}

        self.assertEqual(self.sweep(now=BNOW + 900),
                         [(head, "tried"), (behind, "waits")])

    def test_a_refused_head_with_an_unknown_bucket_is_tried_again(self):
        # Unknown is no evidence that nothing changed.
        head = self.defer("nvidia/glm", at=BNOW)
        self.sweep(now=BNOW + 10)
        self.refuse(head, BNOW + 20)
        behind = self.defer("nvidia/kimi", at=BNOW + 30)

        self.assertEqual(self.sweep(now=BNOW + 900),
                         [(head, "tried"), (behind, "waits")])

    def test_refused_records_on_one_view_take_the_turn_in_rotation(self):
        # Hamming (F974 1): with two records refused on the same view, the
        # one refused longest ago is tried, so time or an input the view
        # does not hold can admit the second; it is not "unchanged" forever.
        first = self.defer(OPUS, at=BNOW)
        second = self.defer("agy/gpt-6", at=BNOW + 1)
        self.assertEqual(self.sweep(now=BNOW + 10),
                         [(first, "tried"), (second, "waits")])
        self.refuse(first, BNOW + 20)
        self.assertEqual(dict(self.sweep(now=BNOW + 900)),
                         {first: "unchanged", second: "tried"})
        self.refuse(second, BNOW + 910)
        self.assertEqual(dict(self.sweep(now=BNOW + 1800)),
                         {first: "tried", second: "unchanged"})
        self.refuse(first, BNOW + 1810)
        self.assertEqual(dict(self.sweep(now=BNOW + 2700)),
                         {first: "unchanged", second: "tried"})

    def test_a_refused_class_1_record_still_goes_before_class_3(self):
        # Hamming (F974 Opus seat, F875): the refused records' rotation is
        # within a class; a class 3 record refused before a class 1 one
        # on the same view does not take the class 1 record's turn.
        low = self.defer(OPUS, at=BNOW, environ={"DCFS_COORDINATOR": "nobody"})
        high = self.defer("agy/gpt-6", at=BNOW + 1,
                          environ={"DCFS_COORDINATOR": "gray"})
        self.assertEqual(self.sweep(now=BNOW + 10),
                         [(high, "tried"), (low, "waits")])
        self.refuse(high, BNOW + 20)
        self.assertEqual(dict(self.sweep(now=BNOW + 900)),
                         {high: "unchanged", low: "tried"})
        self.refuse(low, BNOW + 910)
        for at in (1800, 2700, 3600):
            self.assertEqual(dict(self.sweep(now=BNOW + at)),
                             {high: "tried", low: "unchanged"}, at)
            self.refuse(high, BNOW + at + 10)

    # Hamming (F974 2): admission's answer changes with time where the
    # readings and the charges do not; the state holds what it changes on.
    def test_a_reading_going_stale_changes_the_bucket_state(self):
        keys = {"Gemini week"}
        fresh = self.state(keys, BNOW)
        # A day and a second after the 05:00 reading: admission's STALE.
        self.assertNotEqual(self.state(keys, BNOW + 86400 - 1800 + 1), fresh)

    def test_a_charge_whose_window_ended_changes_the_bucket_state(self):
        self.ledger["reservations"]["r1"] = {
            "charges": {"Gemini week": {
                "points": 3, "window_end": "2026-11-15T06:00:00Z"}}}
        keys = {"Gemini week"}
        self.assertNotEqual(self.state(keys, BNOW + 3600),
                            self.state(keys, BNOW))

    def test_a_newer_reading_after_a_completed_charge_changes_the_state(self):
        # Ledger.reconcile may release a completed charge on a reading
        # read late enough after its completion: the reading's time counts.
        self.ledger["reservations"]["r1"] = {
            "completed_at": "2026-11-15T05:10:00Z",
            "charges": {"Gemini week": {"points": 3,
                                        "window_end": WEEK_END}}}
        keys = {"Gemini week"}
        now = BNOW + 3600
        before = self.state(keys, now)
        self.history.append(reading("Gemini week", 66,
                                    when="2026-11-15T06:00:00Z"))
        self.assertNotEqual(self.state(keys, now), before)

    def test_malformed_rows_and_charges_are_no_crash(self):
        self.history += [{"pool": "Gemini week", "when": 5, "resets": "x"},
                         {"pool": "Gemini week", "when": "2026-11-15T05:20:00Z",
                          "resets": ["no"], "used_pct": 1},
                         "not a row"]
        self.ledger["reservations"]["r1"] = {
            "completed_at": 7,
            "charges": {"Gemini week": {"points": 3, "window_end": "soon"}}}
        self.assertIsNotNone(self.state({"Gemini week"}, BNOW))
        self.ledger["reservations"] = []
        self.assertIsNone(self.state({"Gemini week"}, BNOW))

    def test_the_bucket_state_is_the_admission_inputs_not_the_read_time(self):
        keys = {"agy Claude/GPT week"}
        now = 1_794_726_000  # 2026-11-15T07:00:00Z
        before = self.state(keys, now)
        self.history.append(reading("agy Claude/GPT week", 100,
                                    when="2026-11-15T06:00:00Z"))
        self.assertEqual(self.state(keys, now), before)
        # Its reset passing is a change: admission reads a new window.
        self.assertNotEqual(self.state(keys, 1_795_176_000), before)
        self.assertIsNone(self.state({"nvidia"}, now))

    def explicit(self, entry):
        """A record of `entry` as a screen defers it: explicit, so the
        seed's chains the timer reads do not end it."""
        return deferred_launch.defer(
            self.dir, ["foreman.py"], "/lane", [entry], "full", [], BNOW,
            entry_gone=lambda e: True)

    def timer_sweep(self, home, pools):
        """(status, out, err) of the sweep as the timer runs it, with
        HOME `home` and DCFS_POOLS `pools`."""
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.dict(os.environ, {"HOME": home, "DCFS_POOLS": pools}):
            status = deferred_launch.main(
                ["--dir", self.dir, "sweep"], out=out, err=err,
                clock=lambda: BNOW + 10, start=self.started.append,
                tell=lambda rec, msg: None, proc_root=NO_PROC)
        return status, out.getvalue(), err.getvalue()

    def test_an_unreadable_pools_file_starts_nothing_and_fails(self):
        # Hamming (F974 3): with turns by provider each start ran into
        # admission's own refusal of the pools file, and foreman dropped
        # the record; the sweep starts nothing and says why.
        self.explicit(FLASH)
        with tempfile.TemporaryDirectory() as home:
            pools = os.path.join(home, "pools.toml")
            with open(pools, "w", encoding="utf-8") as f:
                f.write('[[pool]]\nname = "g"\nroutes = "agy/gemini"\n')
            for path in (os.path.join(home, "missing.toml"), pools):
                with self.subTest(path=path):
                    status, out, err = self.timer_sweep(home, path)
                    self.assertNotEqual(status, 0)
                    self.assertEqual(out, "")
                    self.assertIn("pools file", err)
        self.assertEqual(self.started, [])
        self.assertEqual(len(deferred_launch.load(self.dir)), 1)

    def test_malformed_admission_state_is_said_and_records_tried(self):
        flash = self.explicit(FLASH)
        with tempfile.TemporaryDirectory() as home:
            pools = os.path.join(home, "pools.toml")
            with open(pools, "w", encoding="utf-8") as f:
                f.write('[[pool]]\nname = "Gemini week"\nkind = "weekly"\n'
                        'routes = ["agy/gemini"]\n')
            cache = os.path.join(home, ".cache")
            history = os.path.join(cache, "dcfs-dashboard",
                                   "pools_history.json")
            ledger = os.path.join(cache, "dcfs",
                                  "admission_reservations.json")
            os.makedirs(os.path.dirname(history))
            os.makedirs(os.path.dirname(ledger))
            for name, text in (
                    (history, "{"), (history, '{"a": 1}'), (ledger, "{"),
                    (ledger, "[]"), (ledger, '{"reservations": []}')):
                with self.subTest(name=name, text=text):
                    for path in (history, ledger):
                        with open(path, "w", encoding="utf-8") as f:
                            f.write(text if path == name else
                                    "[]" if path == history else "{}")
                    for rec in deferred_launch.load(self.dir):
                        rec.pop("tried_at", None)
                        deferred_launch.write(self.dir, rec)
                    status, out, err = self.timer_sweep(home, pools)
                    self.assertEqual((status, out), (0, flash + "\ttried\n"))
                    self.assertIn("no admission state", err)

    def test_the_timers_sweep_reads_admissions_pools_and_history(self):
        # As the refresh unit runs it: no flags, admission's DCFS_POOLS and
        # its default history and reservations under HOME.
        with tempfile.TemporaryDirectory() as home:
            pools = os.path.join(home, "pools.toml")
            with open(pools, "w", encoding="utf-8") as f:
                f.write("".join(
                    '[[pool]]\nname = "%s"\nkind = "weekly"\nmeter = "agy"\n'
                    'routes = ["%s"]\n' % (name, route) for name, route in (
                        ("Gemini week", "agy/gemini"),
                        ("agy Claude/GPT week", "agy/claude"))))
            history = os.path.join(home, ".cache", "dcfs-dashboard",
                                   "pools_history.json")
            os.makedirs(os.path.dirname(history))
            with open(history, "w", encoding="utf-8") as f:
                json.dump(self.history, f)
            # Explicit entries: the seed's chains do not end the records.
            head, flash = (deferred_launch.defer(
                self.dir, ["foreman.py"], "/lane", [entry], "full", [], at,
                entry_gone=lambda e: True)
                for entry, at in ((OPUS, BNOW), (FLASH, BNOW + 1)))

            def sweep(now):
                out = io.StringIO()
                with mock.patch.dict(os.environ, {
                        "HOME": home, "DCFS_POOLS": pools}):
                    deferred_launch.main(
                        ["--dir", self.dir, "sweep"], out=out,
                        err=io.StringIO(), clock=lambda: now,
                        start=self.started.append,
                        tell=lambda rec, msg: None, proc_root=NO_PROC)
                return out.getvalue()

            self.assertEqual(sweep(BNOW + 10), "%s\ttried\n%s\ttried\n" % (
                head, flash))
            self.refuse(head, BNOW + 20)
            behind = deferred_launch.defer(
                self.dir, ["foreman.py"], "/lane", ["agy/claude-sonnet-5-5"],
                "full", [], BNOW + 30, entry_gone=lambda e: True)
            self.assertEqual(sweep(BNOW + 900), "%s\ttried\n%s\ttried\n%s\t"
                             "unchanged\n" % (flash, behind, head))


# F971 (Main 513-515): Yubaba is free (a zero window); MiniMax's five-hour
# window is paid, perishable, and ramps in its last hour; the Gemini week
# has no ramp.
IDLE_POOLS = [
    {"name": "Yubaba", "kind": "local", "providers": ["yubaba"],
     "window_seconds": 0, "concurrency": 1},
    {"name": "NVIDIA", "kind": "local", "providers": ["nvidia"],
     "window_seconds": 0, "concurrency": 2},
    {"name": "MiniMax five-hour", "kind": "session", "providers": ["minimax"],
     "ramp_hours": 1},
    {"name": "Gemini week", "kind": "weekly", "routes": ["agy/gemini"]},
]
IN_RAMP = "2026-11-15T06:00:00Z"  # half an hour after BNOW
BEFORE_RAMP = "2026-11-15T09:00:00Z"


class IdlePoolTest(unittest.TestCase):
    """F971 (russ's gap at 15:4x PST, 2026-11-15; Main 513-515, 519): a
    free pool, or a perishable one in its last ramp, with no job on it
    while queued work that draws it waits refused, is an event to that
    work's owner, once per episode, and to Main when no owner is known."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = os.path.join(temp.name, "deferred")
        self.told = []
        self.history = []
        self.ledger = {"reservations": {}}

    def defer(self, entry="yubaba/qwen3.8-27b", notify=("wake", "Knuth"),
              not_before=None, refused=True):
        ident = deferred_launch.defer(
            self.dir, ["foreman.py", "--model", entry], "/lane", [entry],
            "admission: refused", list(notify), BNOW - 600,
            not_before=not_before, entry_gone=lambda e: True)
        if refused:
            deferred_launch.update_reason(
                self.dir, ident, "admission: no quota window for Yubaba",
                BNOW - 300)
        return ident

    def idle(self, now=BNOW + 10, pools=IDLE_POOLS, running=(),
             to_main=None, err=None):
        def state(keys, at):
            return deferred_launch.bucket_state(
                keys, pools, self.history, self.ledger, at)
        return deferred_launch.idle_pools(
            self.dir, now, pools, state, running=list(running), tell=
            lambda rec, message: self.told.append((rec["id"], message)),
            err=err, to_main=to_main)

    def test_a_free_pool_with_refused_work_waiting_tells_its_owner(self):
        # Yubaba sat idle after F979 landed while Knuth's screen, refused
        # earlier, could run there; nobody was told until Main asked.
        ident = self.defer()
        self.assertEqual([(i, pool) for i, pool, _ in self.idle()],
                         [(ident, "Yubaba")])
        [(who, message)] = self.told
        self.assertEqual(who, ident)
        self.assertIn("Yubaba", message)
        self.assertIn("no quota window for Yubaba", message)

    def test_its_owner_is_told_once_per_episode(self):
        self.defer()
        self.idle()
        self.assertEqual(self.idle(now=BNOW + 300), [])
        self.assertEqual(len(self.told), 1)

    def test_a_renewal_starts_a_new_episode(self):
        # Cloudflare sat idle after its 16:00 renewal with gemma waiting.
        self.history = [reading("Yubaba", 10, resets="2026-11-15T16:00:00Z")]
        self.defer()
        self.idle()
        self.history.append(reading("Yubaba", 0, when="2026-11-15T05:20:00Z",
                                    resets="2026-11-16T16:00:00Z"))
        self.idle(now=BNOW + 300)
        self.assertEqual(len(self.told), 2)

    def test_a_pool_told_once_is_not_told_again_after_another(self):
        # Hamming, Opus seat f971a (3): X, then Y, then X in one episode of
        # X tells X once. MiniMax's reading turns spent, then back, with
        # the same reset: one episode of its ramp.
        pools = IDLE_POOLS + [{"name": "MiniMax spare", "kind": "local",
                               "routes": ["minimax/"], "window_seconds": 0}]
        self.defer(entry="minimax/m3")
        self.history = [reading("MiniMax five-hour", 40, resets=IN_RAMP)]
        self.idle(pools=pools)
        self.history.append(reading("MiniMax five-hour", 100, resets=IN_RAMP,
                                    when="2026-11-15T05:10:00Z"))
        self.idle(now=BNOW + 300, pools=pools)
        self.history.append(reading("MiniMax five-hour", 40, resets=IN_RAMP,
                                    when="2026-11-15T05:20:00Z"))
        self.idle(now=BNOW + 600, pools=pools)
        self.assertEqual([m.split(" is idle")[0] for _, m in self.told],
                         ["pool MiniMax five-hour", "pool MiniMax spare"])

    def test_a_free_pool_with_no_reading_is_idle_again_after_a_job(self):
        # Hamming, Opus seats f971a (3) and f971b (1): Yubaba has no
        # reading and admission charges a zero window nothing, so a job on
        # it is seen running (/proc, as screen_refusal sees screens); it is
        # told idle, gets busy, and is idle again when the job ends:
        # another episode.
        self.defer()
        self.idle()
        self.assertEqual(self.idle(now=BNOW + 300,
                                   running=[["yubaba/qwen3.8-27b"]]), [])
        self.assertEqual(len(self.idle(now=BNOW + 600)), 1)
        self.assertEqual(len(self.told), 2)

    def test_work_not_refused_yet_or_being_tried_is_left_to_the_sweep(self):
        self.defer(refused=False)
        tried = self.defer()
        rec = [r for r in deferred_launch.load(self.dir)
               if r["id"] == tried][0]
        rec["tried_at"] = BNOW
        deferred_launch.write(self.dir, rec)
        self.assertEqual(self.idle(), [])

    def test_work_held_until_later_is_not_waiting_yet(self):
        self.defer(not_before=BNOW + 3600)
        self.assertEqual(self.idle(), [])
        self.assertEqual(len(self.idle(now=BNOW + 3600)), 1)

    def test_a_pool_with_a_job_running_on_it_is_not_idle(self):
        self.defer()
        self.assertEqual(self.idle(running=[["yubaba/glm-5"]]), [])
        self.assertEqual(len(self.idle(running=[["minimax/m3"]])), 1)

    def test_a_perishable_pool_with_an_open_reservation_is_not_idle(self):
        self.defer(entry="minimax/m3")
        self.history = [reading("MiniMax five-hour", 40, resets=IN_RAMP)]
        self.ledger["reservations"]["r1"] = {"charges": {
            "MiniMax five-hour": {"points": 1, "window_end": IN_RAMP}}}
        self.assertEqual(self.idle(), [])

    def test_a_perishable_pool_is_idle_only_in_its_ramp(self):
        # Main 515: MiniMax is a paid subscription, not a free pool.
        self.defer(entry="minimax/m3")
        self.history = [reading("MiniMax five-hour", 40,
                                resets=BEFORE_RAMP)]
        self.assertEqual(self.idle(), [])
        self.history = [reading("MiniMax five-hour", 40, resets=IN_RAMP)]
        self.assertEqual(len(self.idle()), 1)
        self.assertIn("ramp", self.told[0][1])

    def test_a_perishable_pool_with_no_ramp_or_no_reading_is_not_idle(self):
        self.defer(entry="agy/gemini-3.8-flash")
        self.history = [reading("Gemini week", 40, resets=IN_RAMP)]
        self.assertEqual(self.idle(), [])
        self.defer(entry="minimax/m3")
        self.history = []
        self.assertEqual(self.idle(), [])

    def test_a_spent_pool_is_not_idle(self):
        self.defer(entry="minimax/m3")
        self.history = [reading("MiniMax five-hour", 100, resets=IN_RAMP)]
        self.assertEqual(self.idle(), [])

    def test_work_with_no_owner_is_for_main(self):
        ident = self.defer(notify=())
        [(who, _, message)] = self.idle()
        self.assertEqual(who, ident)
        self.assertEqual(self.told, [])
        self.assertIn("Yubaba", message)

    # F972 (Main 526): a record with no owner is Main's, and Main's inbox
    # takes it unprompted; the sweep's stderr says it only when that fails.
    def test_work_with_no_owner_goes_to_main_not_to_stderr(self):
        self.defer(notify=())
        sent, err = [], io.StringIO()
        [(_, _, message)] = self.idle(
            to_main=lambda text: sent.append(text) or True, err=err)
        self.assertEqual(sent, [message])
        self.assertEqual(err.getvalue(), "")
        self.assertEqual(self.told, [])

    def test_a_failed_delivery_to_main_is_said_on_stderr(self):
        self.defer(notify=())
        err = io.StringIO()
        [(_, _, message)] = self.idle(to_main=lambda text: False, err=err)
        self.assertIn("for Main, no owner known: " + message, err.getvalue())

    def test_work_with_an_owner_is_not_sent_to_main(self):
        self.defer()
        sent = []
        self.idle(to_main=lambda text: sent.append(text) or True)
        self.assertEqual(sent, [])

    def test_main_is_told_once_per_episode(self):
        self.defer(notify=())
        sent = []
        self.idle(to_main=lambda text: sent.append(text) or True)
        self.idle(now=BNOW + 300, to_main=lambda text: sent.append(text))
        self.assertEqual(len(sent), 1)

    def test_tell_main_runs_tell_for_the_sweep_and_reports_the_outcome(self):
        calls = []

        # Main 657: tell.py returns once the message is queued, so the
        # sweep waits on it with no bound.
        def runner(argv, **kwargs):
            calls.append(argv)
            self.assertNotIn("timeout", kwargs)
            return subprocess.CompletedProcess(argv, status[0])

        status = [0]
        self.assertTrue(deferred_launch.tell_main("pool X idle", runner))
        status[0] = 1
        self.assertFalse(deferred_launch.tell_main("pool X idle", runner))
        argv = calls[0]
        self.assertEqual(os.path.basename(argv[2]), "tell.py")
        self.assertEqual(argv[3:], ["--from", "deferred sweep", "Main",
                                    "pool X idle"])

    def test_tell_main_is_false_when_tell_cannot_run(self):
        def runner(argv, **kwargs):
            raise OSError("no python")
        self.assertFalse(deferred_launch.tell_main("x", runner))

    def test_tell_main_returns_queued_while_the_wake_never_ends(self):
        # The real tell.py, with Main's inbox in a temporary directory and a
        # drainer that blocks until the test releases it: the sweep's line
        # is queued and tell_main returns while the send has not ended.
        drainer, release = blocked_child(self.dir)
        state = os.path.join(self.dir, "state")
        given = []

        def runner(argv, **kwargs):
            given.append(kwargs)
            if "timeout" in kwargs:
                raise AssertionError("the sweep waits on tell.py with a "
                                     "bound: %r" % (kwargs["timeout"],))
            return subprocess.run(
                argv + ["--state-dir", state, "--wake-cmd",
                        shlex.join(drainer)], **kwargs)

        self.assertTrue(deferred_launch.tell_main("pool X idle", runner))
        # The drainer is still blocked: the release waits for its read end.
        self.addCleanup(release)
        inbox = os.path.join(state, "main.inbox")
        (name,) = os.listdir(inbox)
        with open(os.path.join(inbox, name), encoding="utf-8") as f:
            self.assertEqual(f.read(), "deferred sweep to Main: pool X idle")

    def timer_idle(self, jobs=(), to_main=None, tell=None,
                   admit=lambda err: [], homeless=False):
        """(status, out, err, told) of the timer's sweep.

        Yubaba is in its pools file and the foreman `jobs` (argvs) in its
        /proc, the first pid 100 and each with its pid as its start time
        (the identity a reservation's holder names); `admit` stands for
        admission's starter, given the HOME it runs in. With `homeless`
        the sweep runs with no HOME. `tell` is called, beside the record
        id's being kept, as the sweep's tell."""
        with tempfile.TemporaryDirectory() as home:
            proc = os.path.join(home, "proc")
            os.makedirs(proc)
            for pid, argv in enumerate(jobs, start=100):
                fake_proc(proc, pid, argv)
                with open(os.path.join(proc, str(pid), "stat"), "w",
                          encoding="utf-8") as f:
                    f.write("%d (python3) S %s %d\n"
                            % (pid, " ".join(["0"] * 18), pid))
            pools = os.path.join(home, "pools.toml")
            with open(pools, "w", encoding="utf-8") as f:
                f.write('[[pool]]\nname = "Yubaba"\nkind = "local"\n'
                        'meter = "availability_mark"\nconcurrency = 1\n'
                        'providers = ["yubaba"]\n')
            history = os.path.join(home, ".cache", "dcfs-dashboard",
                                   "pools_history.json")
            os.makedirs(os.path.dirname(history))
            with open(history, "w", encoding="utf-8") as f:
                f.write("[]")
            out, err, told = io.StringIO(), io.StringIO(), []

            def _tell(rec, message):
                told.append(rec["id"])
                if tell:
                    tell(rec, message)

            with mock.patch.dict(os.environ, {
                    "HOME": home, "DCFS_POOLS": pools}):
                if homeless:
                    del os.environ["HOME"]
                status = deferred_launch.main(
                    ["--dir", self.dir, "sweep"], out=out, err=err,
                    clock=lambda: BNOW + 10, start=lambda rec: None,
                    tell=_tell,
                    proc_root=proc, to_main=to_main or (lambda msg: False),
                    admit=lambda err: admit(home))
        return status, out.getvalue(), err.getvalue(), told

    def test_the_sweep_reads_the_ledger_the_starter_left(self):
        # The starter's decision may reserve a pool (admission's decide
        # writes the ledger), so the idle report reads the ledger after it.
        self.defer()

        def admit(home):
            ledger = os.path.join(home, ".cache", "dcfs",
                                  "admission_reservations.json")
            os.makedirs(os.path.dirname(ledger))
            with open(ledger, "w", encoding="utf-8") as f:
                json.dump({"version": 1, "breaches": {}, "reservations": {
                    "k1": {"charges": {"Yubaba": {
                        "points": 1,
                        "window_end": "2100-01-01T00:00:00+00:00"}}}}}, f)
            return [("k1", "started")]

        status, out, _, told = self.timer_idle(admit=admit)

        self.assertEqual(status, 0)
        self.assertIn("k1\tstarted\n", out)
        self.assertNotIn("idle Yubaba", out)
        self.assertEqual(told, [])

    def test_the_timers_sweep_says_the_idle_pool(self):
        owned, unowned = self.defer(), self.defer(notify=())
        status, out, err, told = self.timer_idle()
        self.assertEqual(status, 0)
        self.assertIn("%s\tidle Yubaba\n" % owned, out)
        self.assertIn("%s\tidle Yubaba\n" % unowned, out)
        self.assertEqual(told, [owned])
        self.assertIn("for Main", err)

    def test_the_timers_sweep_sends_the_unowned_line_to_main(self):
        self.defer(notify=())
        sent = []
        status, _, err, _ = self.timer_idle(
            to_main=lambda msg: sent.append(msg) or True)
        self.assertEqual(status, 0)
        self.assertEqual(len(sent), 1)
        self.assertEqual(err, "")

    @staticmethod
    def ledger_in(home, text):
        """Write admission's ledger under `home` as `text`; none started."""
        path = os.path.join(home, ".cache", "dcfs",
                            "admission_reservations.json")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return []

    def test_the_timers_sweep_sees_the_jobs_running_on_the_pool(self):
        # Hamming, Opus seat f971c (1): main passes /proc's foreman jobs,
        # each counted through the open reservation it carries (F1260).
        self.defer()
        ledger = json.dumps({"version": 1, "breaches": {}, "reservations": {
            "run": {"owner": "o", "provider": "yubaba", "charges": {},
                    "created_at": "2026-11-28T00:00:00+00:00",
                    "kind": "launch", "slot_pools": ["Yubaba"],
                    "holder": {"pid": 1, "start_time": "1"}}}})
        status, out, _, told = self.timer_idle(jobs=[[
            "python3", "-I", "/x/foreman.py", "step", "/t", "/p",
            "--model", "yubaba/qwen3.8-27b", "--reservation-id", "run"]],
            admit=lambda home: self.ledger_in(home, ledger))
        self.assertEqual(status, 0)
        self.assertNotIn("idle Yubaba", out)
        self.assertEqual(told, [])

    @staticmethod
    def one_key(**fields):
        """A ledger, as text, with one key "run" open on Yubaba.

        `fields` are added to the reservation, or replace its own."""
        reservation = {"owner": "o", "provider": "yubaba", "charges": {},
                       "created_at": "2026-11-28T00:00:00+00:00",
                       "kind": "launch", "slot_pools": ["Yubaba"],
                       "holder": {"pid": 1, "start_time": "1"}}
        reservation.update(fields)
        return json.dumps({"version": 1, "breaches": {},
                           "reservations": {"run": reservation}})

    def test_the_sweep_counts_the_holder_of_an_open_key(self):
        """A foreman that carries no key but holds one fills its pool.

        It is the key's holder by pid and start time (F1260)."""
        self.defer()
        ledger = self.one_key(holder={"pid": 100, "start_time": "100"})
        status, out, _, told = self.timer_idle(jobs=[[
            "python3", "-I", "/x/foreman.py", "step", "/t", "/p",
            "--model", "yubaba/qwen3.8-27b"]],
            admit=lambda home: self.ledger_in(home, ledger))
        self.assertEqual(status, 0)
        self.assertNotIn("idle Yubaba", out)
        self.assertEqual(told, [])

    def test_the_sweep_counts_no_foreman_of_a_completed_key(self):
        """A live foreman whose key is completed fills no pool (F1260)."""
        owned = self.defer()
        ledger = self.one_key(completed_at="2026-11-28T00:01:00+00:00")
        status, out, _, _ = self.timer_idle(jobs=[[
            "python3", "-I", "/x/foreman.py", "step", "/t", "/p",
            "--model", "yubaba/qwen3.8-27b", "--reservation-id", "run"]],
            admit=lambda home: self.ledger_in(home, ledger))
        self.assertEqual(status, 0)
        self.assertIn("%s\tidle Yubaba\n" % owned, out)

    def test_a_ledger_of_entries_that_are_not_objects_counts_every_foreman(
            self):
        """Entries or holders that are not objects are no answer.

        The sweep goes on (F1260), and every foreman counts, as for a
        ledger that cannot be read."""
        self.defer()
        ledger = json.dumps({"reservations": {"a": 5, "b": {"holder": 3}}})
        status, out, _, told = self.timer_idle(jobs=[[
            "python3", "-I", "/x/foreman.py", "step", "/t", "/p",
            "--model", "yubaba/qwen3.8-27b"]],
            admit=lambda home: self.ledger_in(home, ledger))
        self.assertEqual(status, 0)
        self.assertNotIn("idle Yubaba", out)
        self.assertEqual(told, [])

    def test_with_no_home_the_sweep_counts_every_foreman(self):
        """No HOME names no ledger, as admission.expand has it (F1260)."""
        self.defer()
        status, out, _, told = self.timer_idle(jobs=[[
            "python3", "-I", "/x/foreman.py", "step", "/t", "/p",
            "--model", "yubaba/qwen3.8-27b"]], homeless=True)
        self.assertEqual(status, 0)
        self.assertNotIn("idle Yubaba", out)
        self.assertEqual(told, [])

    def test_a_number_that_is_not_an_int_counts_every_foreman(self):
        """A key numbered "1" is no ledger to count by (F1260).

        The sweep goes on, and every foreman counts, as for a ledger
        that cannot be read: the foreman that holds and carries no key
        still fills its pool."""
        self.defer()
        status, out, _, told = self.timer_idle(jobs=[[
            "python3", "-I", "/x/foreman.py", "step", "/t", "/p",
            "--model", "yubaba/qwen3.8-27b"]],
            admit=lambda home: self.ledger_in(home, self.one_key(
                serial="1")))
        self.assertEqual(status, 0)
        self.assertNotIn("idle Yubaba", out)
        self.assertEqual(told, [])

    def test_with_no_ledger_to_read_the_sweep_counts_every_foreman(self):
        """An unreadable ledger tells no pool idle that a run fills (F1260)."""
        self.defer()
        status, out, _, told = self.timer_idle(jobs=[[
            "python3", "-I", "/x/foreman.py", "step", "/t", "/p",
            "--model", "yubaba/qwen3.8-27b"]],
            admit=lambda home: self.ledger_in(home, "{not json"))
        self.assertEqual(status, 0)
        self.assertNotIn("idle Yubaba", out)
        self.assertEqual(told, [])

    def test_the_timers_sweep_counts_no_foreman_not_yet_admitted(self):
        """formal/admission_one_slot.tla, Limit 1 (F1260).

        A foreman on the pool that holds and carries no open
        reservation, not yet admitted or deferring, leaves it idle."""
        owned = self.defer()
        status, out, _, _ = self.timer_idle(jobs=[[
            "python3", "-I", "/x/foreman.py", "step", "/t", "/p",
            "--model", "yubaba/qwen3.8-27b"]])
        self.assertEqual(status, 0)
        self.assertIn("%s\tidle Yubaba\n" % owned, out)

    def test_a_pool_with_room_beside_its_job_is_idle_once(self):
        # Hamming, Opus seat f971c (3): NVIDIA runs two at a time; with one
        # job on it there is room, told once while the job runs on.
        self.defer(entry="nvidia/glm-5")
        self.assertEqual(len(self.idle(running=[["nvidia/kimi-k3"]])), 1)
        self.assertEqual(self.idle(now=BNOW + 300,
                                   running=[["nvidia/kimi-k3"]]), [])
        self.assertEqual(self.idle(now=BNOW + 600, running=[
            ["nvidia/kimi-k3"], ["nvidia/qwen"]]), [])

    def test_a_job_ending_beside_another_starts_an_episode(self):
        # Hamming, Opus seat f971d (1) and (2): NVIDIA full, nothing told
        # yet, so only busy keeps the first sweep silent; then one of its
        # two jobs ends while the other runs on, twice: told each time.
        self.defer(entry="nvidia/glm-5")
        one, two = [["nvidia/kimi-k3"]], [["nvidia/kimi-k3"], ["nvidia/qwen"]]
        self.assertEqual(self.idle(running=two), [])
        self.assertEqual(len(self.idle(now=BNOW + 300, running=one)), 1)
        self.assertEqual(self.idle(now=BNOW + 600, running=two), [])
        self.assertEqual(len(self.idle(now=BNOW + 900, running=one)), 1)
        self.assertEqual(len(self.told), 2)

    def test_a_sweep_holds_the_folders_lock_while_it_tells(self):
        # A run's end and the refresh unit sweep at once (F1029): the idle
        # telling must be under the folder's lock, or both read the idle
        # memory before either writes it back and the owner is told twice.
        # A second sweep is not certain to start while the first holds the
        # lock, so the first tell probes it instead: a non-blocking take
        # must fail while the sweep tells.
        ident = self.defer()
        held = []

        def tell(rec, message):
            with open(os.path.join(self.dir, deferred_launch.LOCK),
                      "w") as other:
                try:
                    fcntl.flock(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError:
                    held.append(rec["id"])

        status, _, _, told = self.timer_idle(tell=tell)
        self.assertEqual(status, 0)
        self.assertEqual(told, [ident])
        self.assertEqual(held, [ident])


# The admission command the starter's tests give: any call that starts
# with it is admission's.
ADMISSION = ["admission"]


class StarterTest(unittest.TestCase):
    """The starter of the entries a decision reserved.

    It is the relay of formal/admission_holder_release.tla, which waits for
    the foreman it starts.
    """

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = temp.name
        self.ledger = os.path.join(self.root, "admission_reservations.json")
        self.reservations = {}
        self.decisions = []
        self.calls = []
        self.exits = {}
        self.told = []
        self.err = io.StringIO()

    def reserve(self, key, argv, kind="launch", cwd="/lane", env=None,
                notify=()):
        """Writes a reservation `key` in the ledger, of a launch of `argv`.

        With `argv` None, the reservation keeps no launch.
        """
        entry = {"owner": "o", "provider": "agy",
                 "created_at": "2026-11-23T00:00:00+00:00", "charges": {},
                 "kind": kind, "holder": {"pid": 1, "start_time": "1"},
                 "slot_pools": ["agy"]}
        if argv is not None:
            entry["launch"] = deferred_launch.launch_object(
                argv, cwd, ["agy/m"], list(notify), environ=env or {},
                entry_gone=lambda e: False)
        self.reservations[key] = entry
        with open(self.ledger, "w", encoding="utf-8") as f:
            json.dump({"version": 1, "reservations": self.reservations,
                       "breaches": {}}, f)

    def answer(self, cmd, **kwargs):
        """Answers a call as admission or as a start.

        admission's decide answers the next of `decisions`; a start exits
        as `exits` says for its argv[0], or raises it.
        """
        self.calls.append((list(cmd), kwargs))
        if cmd[:len(ADMISSION)] == ADMISSION:
            out, code = self.decisions.pop(0) if self.decisions else ("", 0)
            return subprocess.CompletedProcess(
                cmd, code, out, "admission: no answer" if code else "")
        code = self.exits.get(cmd[0], 0)
        if isinstance(code, BaseException):
            raise code
        return subprocess.CompletedProcess(cmd, code)

    def tell(self, launch, message):
        self.calls.append((["tell"], {}))
        self.told.append((launch.get("notify"), message))

    def start(self, run=None, environ=None, tell=None):
        return deferred_launch.start_admitted(
            ADMISSION, self.ledger, environ=environ or {"HOME": "/h"},
            run=run or self.answer, err=self.err, tell=tell or self.tell)

    def admission_calls(self):
        return [cmd for cmd, _ in self.calls if cmd[:1] == ADMISSION]

    def starts(self):
        return [(cmd, kwargs) for cmd, kwargs in self.calls
                if cmd[:1] not in (ADMISSION, ["tell"])]

    def test_each_reserved_launch_starts_on_its_reservation(self):
        self.reserve("k1", ["foreman.py", "a"],
                     env={"DCFS_DISPATCHER_STATE": "/s"})
        self.reserve("k2", ["foreman.py", "b"], cwd="/other")
        self.decisions = [("reserved: k1\nreserved: k2\n", 0)]

        result = self.start()

        self.assertEqual(result, [("k1", "started"), ("k2", "started")])
        self.assertEqual(self.admission_calls(), [ADMISSION + ["decide"]])
        (first, one), (second, two) = self.starts()
        self.assertEqual(first, ["foreman.py", "a", "--detach",
                                 "--reservation-id", "k1"])
        self.assertEqual((one["cwd"], one["env"]), (
            "/lane", {"HOME": "/h", "DCFS_DISPATCHER_STATE": "/s"}))
        self.assertEqual(second, ["foreman.py", "b", "--detach",
                                  "--reservation-id", "k2"])
        self.assertEqual((two["cwd"], two["env"]), ("/other", {"HOME": "/h"}))

    def test_the_starter_waits_for_the_foreman_it_starts(self):
        # The relay's design (formal/admission_holder_release.tla, Variant
        # "relay"): the starter, the reservation's holder, outlives the
        # foreman it starts, which hands the run on before it exits.
        # The child says its pid, blocks until the test releases it, then
        # writes its arguments: a starter that returned without waiting
        # would leave it running, or exited but not reaped.
        marker = os.path.join(self.root, "ran")
        blocker, release = blocked_child(os.path.join(self.root, "block"))
        self.reserve("k1", [
            sys.executable, "-c",
            "import os, sys; "
            "open(sys.argv[1] + '.pid', 'w').write(str(os.getpid())); "
            "open(sys.argv[2]).read(); "
            "open(sys.argv[1], 'w').write(' '.join(sys.argv[3:]))",
            marker, blocker[-1]], cwd=self.root)
        self.decisions = [("reserved: k1\n", 0)]
        released = threading.Thread(target=release)
        released.start()

        def unblock():
            # A starter that never ran the child leaves release waiting
            # for a reader; a reader's open lets it finish (man 7 fifo).
            if released.is_alive():
                os.close(os.open(blocker[-1], os.O_RDONLY | os.O_NONBLOCK))
            released.join()
        self.addCleanup(unblock)

        def run(cmd, **kwargs):
            if cmd[:1] == ADMISSION:
                return self.answer(cmd, **kwargs)
            return subprocess.run(cmd, **kwargs)

        result = self.start(run=run, environ={"PATH": os.environ["PATH"]})

        self.assertEqual(result, [("k1", "started")])
        with open(marker, encoding="utf-8") as f:
            self.assertEqual(f.read(), "--detach --reservation-id k1")
        with open(marker + ".pid", encoding="utf-8") as f:
            pid = int(f.read())
        with self.assertRaises(ProcessLookupError):
            os.kill(pid, 0)

    def test_a_failed_start_releases_its_reservation_and_tells(self):
        self.reserve("k1", ["bad"], notify=["wake", "S"])
        self.reserve("k2", ["foreman.py"])
        self.exits = {"bad": 2}
        self.decisions = [("reserved: k1\n", 0), ("reserved: k2\n", 0)]

        result = self.start()

        self.assertEqual(result, [("k1", "start failed: exit 2"),
                                  ("k2", "started")])
        self.assertEqual(self.admission_calls(), [
            ADMISSION + ["decide"],
            ADMISSION + ["decide", "--event", "start-failed",
                         "--reservation-id", "k1"]])
        # The launcher is told after the release, which it is told of.
        self.assertEqual([cmd[:2] for cmd, _ in self.calls], [
            ADMISSION + ["decide"], ["bad", "--detach"],
            ADMISSION + ["decide"], ["tell"],
            ["foreman.py", "--detach"]])
        ((notify, message),) = self.told
        self.assertEqual(notify, ["wake", "S"])
        self.assertIn("k1", message)
        self.assertIn("exit 2", message)
        self.assertIn("its reservation is released", message)

    def test_a_failed_start_whose_release_has_no_answer_says_so(self):
        self.reserve("k1", ["bad"], notify=["wake", "S"])
        self.exits = {"bad": 2}
        self.decisions = [("reserved: k1\n", 0), ("", 3)]

        result = self.start()

        self.assertEqual(result, [("k1", "start failed: exit 2")])
        ((_, message),) = self.told
        self.assertNotIn("is released", message)
        self.assertIn("gave no answer", message)
        self.assertIn("no answer", self.err.getvalue())

    def test_a_notify_that_cannot_run_is_said_and_the_rest_start(self):
        self.reserve("k1", ["bad"], notify=["/nonexistent/wake"])
        self.reserve("k2", ["foreman.py"])
        self.exits = {"bad": 2}
        self.decisions = [("reserved: k1\nreserved: k2\n", 0), ("", 0)]

        result = self.start(tell=deferred_launch.tell_launcher)

        self.assertEqual(result, [("k1", "start failed: exit 2"),
                                  ("k2", "started")])
        self.assertIn("/nonexistent/wake", self.err.getvalue())

    def test_a_launch_reservation_with_no_launch_is_a_failed_start(self):
        # No drainer starts a launch: one with nothing to start is released.
        self.reserve("k1", None)
        self.decisions = [("reserved: k1\n", 0), ("", 0)]

        result = self.start()

        self.assertEqual(result, [("k1", "start failed: no launch kept")])
        self.assertEqual(self.starts(), [])
        self.assertEqual(self.admission_calls()[1], ADMISSION + [
            "decide", "--event", "start-failed", "--reservation-id", "k1"])

    def test_a_starter_that_unwinds_releases_what_it_did_not_start(self):
        # k2's foreman may have started its detached run before the
        # interrupt, which then holds k2: the starter leaves k2 to the
        # holder release, which sees that run, and releases only k3.
        self.reserve("k1", ["foreman.py", "a"])
        self.reserve("k2", ["interrupted"])
        self.reserve("k3", ["foreman.py", "c"])
        self.exits = {"interrupted": KeyboardInterrupt()}
        self.decisions = [("reserved: k1\nreserved: k2\nreserved: k3\n", 0)]

        with self.assertRaises(KeyboardInterrupt):
            self.start()

        self.assertEqual(self.admission_calls()[1:], [ADMISSION + [
            "reservation-failed", "--reservation-id", "k3"]])

    def test_a_starter_that_unwinds_in_a_release_releases_every_queued_key(
            self):
        # Interrupted in the start-failed decide, the starter has no start
        # in flight: k1's start has failed, so k1 is released with k2.
        self.reserve("k1", ["bad"])
        self.reserve("k2", ["foreman.py"])
        self.exits = {"bad": 2}
        self.decisions = [("reserved: k1\nreserved: k2\n", 0)]

        def run(cmd, **kwargs):
            if "start-failed" in cmd:
                self.calls.append((list(cmd), kwargs))
                raise KeyboardInterrupt()
            return self.answer(cmd, **kwargs)

        with self.assertRaises(KeyboardInterrupt):
            self.start(run=run)

        self.assertEqual(self.admission_calls()[2:], [ADMISSION + [
            "reservation-failed", "--reservation-id", "k1",
            "--reservation-id", "k2"]])

    def test_a_starter_that_unwinds_leaves_a_queued_turn_to_its_drainer(
            self):
        # k2 is a turn's reservation, its drainer's (F1100), which may
        # already be running on it: the unwind releases only k3.
        self.reserve("k1", ["interrupted"])
        self.reserve("k2", None, kind="turn")
        self.reserve("k3", ["foreman.py", "c"])
        self.exits = {"interrupted": KeyboardInterrupt()}
        self.decisions = [("reserved: k1\nreserved: k2\nreserved: k3\n", 0)]

        with self.assertRaises(KeyboardInterrupt):
            self.start()

        self.assertEqual(self.admission_calls()[1:], [ADMISSION + [
            "reservation-failed", "--reservation-id", "k3"]])

    def test_a_turn_the_start_failed_decide_reserved_is_left_on_unwind(
            self):
        # The start-failed decide reserves turn k2 and launch k3, and the
        # starter unwinds as it tells k1's launcher: k1 and k3 are
        # released, and k2 is left to its drainer.
        self.reserve("k1", ["bad"])
        self.reserve("k2", None, kind="turn")
        self.reserve("k3", ["foreman.py", "c"])
        self.exits = {"bad": 2}
        self.decisions = [("reserved: k1\n", 0),
                          ("reserved: k2\nreserved: k3\n", 0)]

        def tell(launch, message):
            raise KeyboardInterrupt()

        with self.assertRaises(KeyboardInterrupt):
            self.start(tell=tell)

        self.assertEqual(self.admission_calls()[2:], [ADMISSION + [
            "reservation-failed", "--reservation-id", "k1",
            "--reservation-id", "k3"]])

    def test_an_unwind_that_cannot_read_the_ledger_releases_nothing(self):
        # Which queued key is a turn's is not known, so none is released;
        # the launches' reservations, held by the starter, are left to the
        # holder release once it has exited (Ledger.release_dead).
        self.reserve("k1", ["interrupted"])
        self.reserve("k2", ["foreman.py", "b"])
        self.decisions = [("reserved: k1\nreserved: k2\n", 0)]

        def run(cmd, **kwargs):
            if cmd[:1] == ["interrupted"]:
                os.remove(self.ledger)
                os.mkdir(self.ledger)
                raise KeyboardInterrupt()
            return self.answer(cmd, **kwargs)

        with self.assertRaises(KeyboardInterrupt):
            self.start(run=run)

        self.assertEqual(self.admission_calls(), [ADMISSION + ["decide"]])
        self.assertIn("reservations k2 were not released: admission's "
                      "ledger cannot be read", self.err.getvalue())

    def test_a_started_key_is_released_by_no_unwind(self):
        # A KeyboardInterrupt is raised wherever the main thread is: one
        # raised at any line of start_admitted after k1's foreman exited 0,
        # its detached run then running, leaves k1 to the holder release.
        # A trace function that raises makes the frame raise at that line
        # (sys.settrace: its error propagates); each round raises one line
        # later, until a round runs to its end.
        self.reserve("k1", ["foreman.py", "a"])
        self.reserve("k2", ["foreman.py", "b"])
        started = []

        def run(cmd, **kwargs):
            done = self.answer(cmd, **kwargs)
            if cmd[:2] == ["foreman.py", "a"]:
                started.append(cmd)
            return done

        code = deferred_launch.start_admitted.__code__
        rounds = 0
        while True:
            rounds += 1
            self.calls, lines = [], []
            started.clear()
            self.decisions = [("reserved: k1\nreserved: k2\n", 0)]

            def local(frame, event, arg, at=rounds):
                if event == "line" and started:
                    lines.append(frame.f_lineno)
                    if len(lines) == at:
                        raise KeyboardInterrupt()
                return local

            def tracer(frame, event, arg):
                return local if frame.f_code is code else None

            previous = sys.gettrace()
            sys.settrace(tracer)
            try:
                self.start(run=run)
                interrupted = False
            except KeyboardInterrupt:
                interrupted = True
            finally:
                sys.settrace(previous)
            with self.subTest(line=lines[-1] if interrupted else None):
                self.assertEqual(
                    [cmd for cmd in self.admission_calls()
                     if "reservation-failed" in cmd and "k1" in cmd], [])
            if not interrupted:
                break
        self.assertGreater(rounds, 3)

    def test_a_starter_that_unwinds_in_its_only_start_releases_nothing(self):
        self.reserve("k1", ["interrupted"])
        self.exits = {"interrupted": KeyboardInterrupt()}
        self.decisions = [("reserved: k1\n", 0)]

        with self.assertRaises(KeyboardInterrupt):
            self.start()

        self.assertEqual(self.admission_calls(), [ADMISSION + ["decide"]])

    def test_a_release_on_unwind_that_fails_keeps_the_first_error(self):
        self.reserve("k1", ["interrupted"])
        self.reserve("k2", ["foreman.py"])
        self.exits = {"interrupted": KeyboardInterrupt()}
        self.decisions = [("reserved: k1\nreserved: k2\n", 0), ("", 3)]

        with self.assertRaises(KeyboardInterrupt):
            self.start()

        self.assertIn("reservations k2 were not released",
                      self.err.getvalue())

    def test_a_release_on_unwind_that_cannot_run_keeps_the_first_error(self):
        self.reserve("k1", ["interrupted"])
        self.reserve("k2", ["foreman.py"])
        self.exits = {"interrupted": KeyboardInterrupt()}
        self.decisions = [("reserved: k1\nreserved: k2\n", 0)]

        def run(cmd, **kwargs):
            if "reservation-failed" in cmd:
                raise FileNotFoundError("no admission")
            return self.answer(cmd, **kwargs)

        with self.assertRaises(KeyboardInterrupt):
            self.start(run=run)

        self.assertIn("reservations k2 were not released: "
                      "FileNotFoundError: no admission", self.err.getvalue())

    def test_a_decide_that_cannot_run_starts_nothing(self):
        def run(cmd, **kwargs):
            raise FileNotFoundError("no admission")

        self.assertEqual(self.start(run=run), [])
        self.assertIn("gave no answer: no admission", self.err.getvalue())

    def test_admit_waiting_runs_admission_on_its_own_ledger(self):
        calls = []
        with tempfile.TemporaryDirectory() as home, mock.patch.dict(
                os.environ, {"HOME": home}), mock.patch.object(
                    deferred_launch, "start_admitted",
                    lambda cmd, ledger, err: calls.append((cmd, ledger))
                    or [("k1", "started")]):
            self.assertEqual(deferred_launch.admit_waiting(self.err),
                             [("k1", "started")])
            ledger = os.path.join(home, ".cache", "dcfs",
                                  "admission_reservations.json")
        script = os.path.join(os.path.dirname(os.path.abspath(
            deferred_launch.__file__)), "admission.py")
        self.assertEqual(calls, [([sys.executable, "-I", script], ledger)])

    def test_a_start_that_cannot_run_is_a_failed_start(self):
        self.reserve("k1", ["gone"])
        self.exits = {"gone": FileNotFoundError("no such lane")}
        self.decisions = [("reserved: k1\n", 0)]

        result = self.start()

        self.assertEqual(result, [("k1", "start failed: no such lane")])
        self.assertEqual(self.admission_calls()[1], ADMISSION + [
            "decide", "--event", "start-failed", "--reservation-id", "k1"])

    def test_a_decision_with_no_answer_starts_nothing(self):
        self.reserve("k1", ["foreman.py"])
        self.decisions = [("", 3)]

        result = self.start()

        self.assertEqual(result, [])
        self.assertEqual(self.starts(), [])
        self.assertIn("no answer", self.err.getvalue())

    def test_a_turns_reservation_is_left_to_its_drainer(self):
        # A turn's reservation is its drainer's to start (F1100).
        self.reserve("k1", None, kind="turn")
        self.decisions = [("reserved: k1\n", 0)]

        result = self.start()

        self.assertEqual(result, [("k1", "left to its drainer")])
        self.assertEqual(self.starts(), [])

    def test_the_sweep_starts_the_admitted_entries(self):
        with tempfile.TemporaryDirectory() as home, mock.patch.dict(
                os.environ, {"HOME": home}):
            out = io.StringIO()

            code = deferred_launch.main(
                ["--dir", os.path.join(self.root, "deferred"), "sweep"],
                out=out, err=io.StringIO(), clock=lambda: NOW,
                start=lambda rec: None, tell=lambda rec, msg: None,
                proc_root=NO_PROC, admit=lambda err: [("k1", "started")])

        self.assertEqual(code, 0)
        self.assertIn("k1\tstarted", out.getvalue())


if __name__ == "__main__":
    unittest.main()
