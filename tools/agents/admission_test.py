# SPDX-License-Identifier: MIT
"""Tests for admission: whether a job may start now, from a pool's line,
its concurrency limit and the jobs already running."""

import copy
import datetime
import io
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import typing
import unittest
from unittest import mock

import admission
import admission_reservations
import deferred_launch
import foreman
import foreman_session
import model_chain
import outage_fixture
import pick_cost

NOW = datetime.datetime(2026, 11, 4, 12, 0, 0, tzinfo=datetime.timezone.utc)
SESSION_POOL = ('[[pool]]\nname = "one"\nkind = "session"\n'
                'window_seconds = 0\n')
RESETS = "2026-11-06T12:00:00Z"  # 48 hours after NOW.


def setUpModule():
    """An isolated ledger and decisions log, so that no test reads or
    writes the real ones under ~/.cache/dcfs."""
    global RUNS
    RUNS = tempfile.TemporaryDirectory()
    ledger = mock.patch.object(admission, "DEFAULT_RESERVATIONS",
                               os.path.join(RUNS.name, "reservations.json"))
    ledger.start()
    unittest.addModuleCleanup(ledger.stop)
    decisions = mock.patch.object(
        admission, "DEFAULT_DECISIONS",
        os.path.join(RUNS.name, "decisions.jsonl"))
    decisions.start()
    unittest.addModuleCleanup(decisions.stop)
    unittest.addModuleCleanup(RUNS.cleanup)


def reading(pool, hours_ago, used, resets=RESETS):
    when = NOW - datetime.timedelta(hours=hours_ago)
    return {"pool": pool, "when": when.strftime("%Y-%m-%dT%H:%M:%SZ"),
            "used_pct": used, "resets": resets}


def weekly(name="Claude week", **extra):
    pool = {"name": name, "kind": "weekly", "target": 95}
    pool.update(extra)
    return pool


def no_running_keys():
    """Ledger.release_dead's `started` when no running job carries a key."""
    return set()


CASE_FITS = "fits"
CASE_WAITS = "waits holding its pools"
CASE_WAITS_HOLDING_NONE = "waits holding none"
CASE_NO_ANSWER = "no answer"
# decide's view of CASE_WAITS: x's pools held, y waits. x with no answer
# holds no pool (russ, 2026-11-21), so decide reserves y as for
# CASE_WAITS_HOLDING_NONE.
CASE_HELD = "x's pools held"


class JudgementCase(typing.NamedTuple):
    """One row of the judgement table: x's inputs and its outcome."""

    outcome: str
    bad: str = 'kind = "weekly"\ntarget = 95\n'
    rows: tuple = (reading("bad", 0, 10),)
    model: str = "xtest/m"
    marks: str = ""
    bound: float = 2
    api: str = ""
    running: bool = False


class SlotCell(typing.NamedTuple):
    """A pool where a started job keeps its reserved slot."""

    pools: str
    reason: str
    which: tuple = ("--model", "test/m")
    chain_model: str = "test/m"


class WaitingSetTest(unittest.TestCase):
    """The waiting-set walk uses the ordinary reservation predicate."""

    def setUp(self):
        """Isolate the ledger and reuse the weekly pool and meter fixtures."""
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = pathlib.Path(root.name)
        self.ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        self.contexts = {}
        self.pools = [weekly("one", providers=["test"], chained=True),
                      weekly("two", providers=["other"], chained=True)]
        self.history = [reading(name, 0, 60) for name in ("one", "two")]
        (self.root / "pools.toml").write_text(
            '[[pool]]\nname = "one"\nkind = "weekly"\n'
            'providers = ["test"]\ntarget = 95\n'
            '[[pool]]\nname = "two"\nkind = "weekly"\n'
            'providers = ["other"]\ntarget = 95\n', encoding="utf-8")
        (self.root / "chains.toml").write_text(
            '[dcfs-implementer]\nmodels = ["test/m", "other/m"]\n',
            encoding="utf-8")
        self.save_history()

    def save_history(self):
        """Publish the in-memory history for the CLI's replay."""
        (self.root / "history.json").write_text(
            json.dumps(self.history), encoding="utf-8")

    def argv(self, key, bound=2, extra=(), which=("--model", "test/m")):
        """A check with all external inputs pinned inside this fixture.

        `which` names the work (--model or --pool).
        """
        return ["check", *which, "--priority", "3",
                "--pools", str(self.root / "pools.toml"),
                "--history", str(self.root / "history.json"),
                "--chains", str(self.root / "chains.toml"),
                "--availability", str(self.root / "marks.json"),
                "--reservations", str(self.root / "ledger.json"),
                "--reservation-id", key, "--reservation-owner", "owner",
                "--cost-bound-points", str(bound), *extra]

    def join(self, key, bound=2, pools=("one",), kind="launch",
             which=("--model", "test/m"), **job):
        """Add work and its injected, fully priced admission inputs."""
        self.ledger.join(key, "owner", kind, list(pools),
                         self.argv(key, bound, which=which), NOW)
        self.contexts[key] = {
            "job": dict({"priority": 3, "class": 3}, **job),
            "pools": [pool for pool in self.pools if pool["name"] in pools],
            "history": self.history, "running": [], "queued": [],
            "owner": "owner", "provider": "test", "bound": bound}

    def judge(self, key, entry, now):
        """Supply the same context a stored check's arguments supply."""
        del entry, now
        return self.contexts[key]

    def walk(self, now=NOW):
        """Return the ids and waiting reasons from one atomic walk."""
        return admission.decide(self.ledger, self.judge, now)

    def cli(self, argv):
        """Run the actual parser and CLI against isolated files."""
        out, err = io.StringIO(), io.StringIO()
        status = admission.main(argv, out, err)
        return status, out.getvalue(), err.getvalue()

    def command(self, name, *extra):
        """Run a set command at the fixture's fixed time."""
        return self.cli([name, *extra, "--reservations",
                         str(self.root / "ledger.json"),
                         "--now", NOW.isoformat()])

    def publish(self):
        """Persist the seed set before exercising its public commands."""
        admission_reservations.write(str(self.root / "ledger.json"),
                                     self.ledger.body)

    def test_job_entries_ignores_flags_after_the_separator(self):
        worker = ["--model", "worker/m", "--review-backend", "opencode",
                  "--review-model", "review/m"]
        for positional in (["--single"], ["--read-only"],
                           ["--model=wrong/m", "--backend", "claude",
                            "--review-model=wrong/review"]):
            with self.subTest(positional=positional):
                self.assertEqual(admission.job_entries(
                    worker + ["--"] + positional), ["worker/m", "review/m"])
        self.assertEqual(admission.job_entries(
            ["--", "--model", "positional/m"]), [])

    def test_a_whitespace_only_job_model_has_no_entries(self):
        self.assertEqual(admission.job_entries(["--model", "   "]), [])

    def test_an_empty_review_model_has_no_entries(self):
        for backend in ("agy", "claude", "opencode"):
            for model in ("", "   "):
                with self.subTest(backend=backend, model=model):
                    self.assertEqual(admission.job_entries([
                        "--model", "worker/m", "--review-backend", backend,
                        "--review-model", model]), [])

    def test_a_padded_review_model_uses_its_normalized_entry(self):
        self.assertEqual(admission.job_entries([
            "--model", "worker/m", "--review-backend", "claude",
            "--review-model", " haiku "]), ["worker/m", "max/haiku"])

    def test_api_jobs_use_the_shared_backend_resolver(self):
        for model in ("api/claude-opus-5-5", " api/claude-opus-5-5 "):
            with self.subTest(model=model):
                entries = admission.job_entries(
                    ["--model", model, "--single"])
                self.assertEqual(len(entries), 1)
                self.assertEqual(model_chain.parse_entry(entries[0]).backend,
                                 "api")
                self.assertEqual(admission.choose_backend("auto", model),
                                 "api")

    def test_rank_precedes_arrival(self):
        """PriorityOrder."""
        self.join("old", **{"class": 3})
        self.join("better", **{"class": 1})
        self.assertEqual(self.walk()[0], ["better", "old"])

    def test_route_only_waiting_screens_reserve_one_slot(self):
        """Slot/WalkStep count pool names."""
        self.pools[0] = weekly("one", routes=["agy/gemini"], chained=False)
        self.join("first")
        self.join("second")
        reserved, reasons = self.walk()
        self.assertEqual(reserved, ["first"])
        self.assertIn("one screen at a time", reasons["second"])

    def test_providerless_pool_reservations_count_slots(self):
        """FreeSlot counts pool names."""
        self.pools[0] = {"name": "one", "kind": "session",
                         "window_seconds": 0, "concurrency": 1,
                         "chained": True}
        self.join("first")
        self.join("second")
        self.assertEqual(self.walk()[0], ["first"])

    def test_waiting_arguments_drop_transient_pid_and_escape_id(self):
        """Request stores replayable work."""
        argv = admission._waiting_argv(self.argv("old", extra=(
            "--exclude-pid", "123", "--exclude-pid=456")), "-key")
        args = admission._parser().parse_args(argv)
        self.assertEqual(args.exclude_pid, [])
        self.assertEqual(args.reservation_id, "-key")

    def test_abbreviated_join_and_now_flags_are_rejected(self):
        """Request cannot freeze time."""
        for extra in (("--join",), ("--no", NOW.isoformat())):
            with self.subTest(extra=extra), self.assertRaises(SystemExit):
                admission._parser().parse_args(self.argv("a", extra=extra))
        with self.assertRaises(SystemExit):
            admission._parser().parse_args(["waiting", "--no", "x"])

    def test_join_excludes_active_caller_from_earlier_head(self):
        """Request/FreeSlot excludes caller."""
        self.free_pool()
        self.join("head")
        self.ledger.waiting()["head"]["argv"] += [
            "--running-from-proc", str(self.proc)]
        caller = self.proc / "987650"
        caller.mkdir()
        (caller / "cmdline").write_bytes(
            b"python3\0foreman.py\0--model\0test/m\0")
        self.publish()
        status, out, err = self.cli(self.argv("later", extra=(
            "--join-set", "--now", NOW.isoformat(),
            "--running-from-proc", str(self.proc),
            "--exclude-pid", "987650")))
        self.assertEqual((status, out), (1, ""))
        self.assertIn("concurrency", err)
        self.assertEqual(set(self.saved().body["reservations"]), {"head"})

    def pre_pool_refusals(self):
        """Each pre-pool refusal _judged_pools gives, as argv edits."""
        credit = self.root / "api.json"
        credit.write_text("{}", encoding="utf-8")
        (self.root / "api.json.poisoned").write_text(
            "unaccounted spend", encoding="utf-8")
        api = self.root / "api-pools.toml"
        api.write_text((self.root / "pools.toml").read_text(
            encoding="utf-8").replace('providers = ["test"]',
                                      'providers = ["test", "api"]'),
                       encoding="utf-8")

        def model(argv, name):
            argv[argv.index("--model") + 1] = name

        def marks(argv):
            (self.root / "marks.json").write_text("not json",
                                                  encoding="utf-8")

        def ledger(argv):
            model(argv, "api/model")
            argv[argv.index("--pools") + 1] = str(api)
            argv += ["--api-ledger", str(credit)]

        def pool(argv):
            argv[1:3] = ["--pool", "gone"]

        return {"unreadable marks": (marks, "no answer"),
                "api model of no pool": (
                    lambda argv: model(argv, "api/model"), "no pool"),
                "refusing API ledger": (ledger, "unaccounted spend"),
                "unknown pool": (pool, "no pool named gone")}

    def test_join_set_with_a_pre_pool_refusal_fails_and_writes_nothing(self):
        """A fresh join or a rejoin with no answer exits 3 unwritten.

        Request requires an answer; only
        an entry already stored waits without an answer, holding no pools.
        """
        for name, (edit, reason) in self.pre_pool_refusals().items():
            for key in ("fresh", "head"):
                with self.subTest(refusal=name, key=key):
                    (self.root / "marks.json").unlink(missing_ok=True)
                    self.ledger = admission_reservations.Ledger({
                        "version": 1, "reservations": {}, "breaches": {}})
                    self.join("head", 10)
                    self.publish()
                    path = self.root / "ledger.json"
                    before = path.read_bytes()
                    argv = self.argv(key, extra=(
                        "--join-set", "--now", NOW.isoformat()))
                    edit(argv)
                    status, out, err = self.cli(argv)
                    self.assertEqual((status, out),
                                     (admission.NOT_CAPACITY, ""))
                    self.assertIn(reason, err)
                    self.assertEqual(path.read_bytes(), before)

    def test_join_set_probes_a_rejoin_with_the_given_proc_root(self):
        """A rejoin's probe names its holder from --running-from-proc.

        The launcher exists only under the given root, as it does in a
        pid namespace; read from the host's /proc it would be gone.
        """
        self.free_pool()
        self.join("head")
        self.publish()
        self.holder_stat(99999999)
        with mock.patch("os.getppid", return_value=99999999):
            status, out, err = self.join_cli("head")
        self.assertEqual((status, out, err), (
            0, "admitted: test/m\nreservation: head\n", ""))
        self.assertEqual(self.saved().body["reservations"]["head"]["holder"],
                         {"pid": 99999999, "start_time": "100"})

    def test_mark_refusal_does_not_block_other_work(self):
        """Blocks is pool, not job refusal."""
        for target, later, extra in (
                ("test@non-deciding", "test/m", ("--deciding",)),
                ("test/m", "test/healthy", ())):
            with self.subTest(target=target):
                self.ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                (self.root / "marks.json").write_text(json.dumps({"marks": {
                    target: {"until": RESETS, "reason": "fixture"}}}),
                    encoding="utf-8")
                self.join("marked")
                self.join("healthy")
                self.ledger.waiting()["healthy"]["argv"][2] = later
                self.ledger.waiting()["healthy"]["argv"] += list(extra)
                self.publish()
                self.assertEqual(self.command("decide")[1],
                                 "reserved: healthy\n")

    def test_money_gate_refusal_holds_no_pool(self):
        """A pre-pool no-answer is never admitted and holds no pool."""
        self.join("head")
        self.join("same")
        self.join("other", pools=("two",))
        self.contexts["head"]["refusal"] = "money gate refused"
        reserved, reasons = self.walk()
        self.assertEqual(reserved, ["same", "other"])
        self.assertEqual(reasons["head"], "no answer: money gate refused")

    def assert_stored_refusal_holds_no_pool(self, reason):
        """A pre-pool refusal keeps its place and holds no pool idle."""
        self.join("same")
        self.join("other", pools=("two",))
        self.ledger.waiting()["same"]["argv"][1:3] = ["--pool", "one"]
        self.ledger.waiting()["other"]["argv"][2] = "other/m"
        self.publish()
        status, out, err = self.command("decide")
        self.assertEqual(
            (status, out), (0, "reserved: same\nreserved: other\n"), err)
        waiting = self.saved().waiting()
        self.assertEqual(set(waiting), {"head"})
        context = admission._waiting_context(
            "head", waiting["head"], NOW, io.StringIO())
        self.assertEqual(context.get("mark"), None)
        self.assertIn(reason, context.get("refusal") or "")
        status, out, err = self.command("waiting")
        self.assertEqual(status, 0, err)
        self.assertIn("waiting: head (launch): no answer: " + reason, out)
        self.assertEqual(set(self.saved().body["reservations"]),
                         {"same", "other"})

    def replace_test_provider(self):
        """Change pool ownership after a test/m entry joined."""
        path = self.root / "pools.toml"
        path.write_text(path.read_text(encoding="utf-8").replace(
            'providers = ["test"]', 'providers = ["replacement"]'),
            encoding="utf-8")

    def test_model_losing_all_pools_is_judged_as_check_judges_it(self):
        """A model that loses every pool is judged as check judges it.

        A model of no pool is admitted, as check admits it (README, "a
        model of no pool is admitted"): its entry is reserved with no slot,
        its reservation kept for its starter, and leaves the set, and the
        work behind it is judged on its own pools.
        """
        self.join("head")
        self.join("same")
        self.join("other", pools=("two",))
        self.ledger.waiting()["same"]["argv"][1:3] = ["--pool", "one"]
        self.ledger.waiting()["other"]["argv"][2] = "other/m"
        self.publish()
        self.replace_test_provider()
        status, out, err = self.command("decide")
        self.assertEqual(
            (status, out), (0, "reserved: head\nreserved: same\n"
                            "reserved: other\n"), err)
        self.assertEqual(self.saved().waiting(), {})
        self.assertEqual(set(self.saved().body["reservations"]),
                         {"head", "same", "other"})
        self.assertNotIn("matches no pool", err)

    def test_unreadable_marks_are_no_answer_holding_no_pool(self):
        """ChainError is a no-answer, not a skippable model mark."""
        self.join("head")
        broken = self.root / "broken-marks.json"
        broken.write_text("{not json", encoding="utf-8")
        self.ledger.waiting()["head"]["argv"] += [
            "--availability", str(broken)]
        self.assert_stored_refusal_holds_no_pool("cannot read the marks")

    def test_api_model_without_pool_is_no_answer_holding_no_pool(self):
        """An API model without pacing is a pre-pool no-answer."""
        self.join("head")
        self.ledger.waiting()["head"]["argv"][2] = "api/model"
        self.ledger.waiting()["head"]["argv"] += [
            "--api-ledger", str(self.root / "api.json")]
        self.assert_stored_refusal_holds_no_pool(
            "api/model matches no pool, so nothing paces it: refused")

    def test_judge_programming_errors_propagate_without_ledger_changes(self):
        """Bad judge code propagates; it is not an entry with no answer."""
        self.join("head")
        self.publish()
        before = copy.deepcopy(self.ledger.body)
        path = self.root / "ledger.json"
        saved = path.read_bytes()
        for error in (KeyError, TypeError):
            def judge(key, entry, now):
                raise error("judge bug")

            with self.subTest(error=error), self.assertRaises(error):
                admission.decide(self.ledger, judge, NOW)
            self.assertEqual(self.ledger.body, before)
            self.assertEqual(path.read_bytes(), saved)

    def test_walk_programming_errors_propagate_without_disk_changes(self):
        """A predicate bug after validation aborts the ledger transaction."""
        self.join("head")
        self.publish()
        path = self.root / "ledger.json"
        saved = path.read_bytes()
        for error in (KeyError, TypeError):
            validating = False
            validate = admission._no_answer

            def probe(*args, **kwargs):
                nonlocal validating
                validating = True
                try:
                    return validate(*args, **kwargs)
                finally:
                    validating = False

            class Running(list):
                """Fail on the walk, not the earlier validation probe."""

                def __iter__(self):
                    if not validating:
                        raise error("predicate bug")
                    return super().__iter__()

            self.contexts["head"]["running"] = Running()
            with self.subTest(error=error), self.assertRaises(error), \
                    mock.patch.object(admission, "_no_answer", probe):
                with admission_reservations.transaction(str(path)) as ledger:
                    admission.decide(ledger, self.judge, NOW)
            self.assertEqual(path.read_bytes(), saved)

    def free_pool(self, concurrency=1):
        """Make slots the only constraint, including after a window reset."""
        (self.root / "pools.toml").write_text(
            '[[pool]]\nname = "one"\nkind = "session"\n'
            'providers = ["test"]\nwindow_seconds = 0\n'
            'concurrency = %d\n' % concurrency, encoding="utf-8")
        self.proc = self.root / "proc"
        self.proc.mkdir(exist_ok=True)
        self.holder_stat(os.getppid())

    def holder_stat(self, pid, start="100"):
        """Field 22 follows a comm containing spaces and parentheses."""
        directory = self.proc / str(pid)
        directory.mkdir(exist_ok=True)
        (directory / "stat").write_text(
            "%d (launcher ) name) S %s %s 0 0\n" % (
                pid, " ".join(["0"] * 18), start), encoding="utf-8")

    def join_cli(self, key):
        """Request work through the transaction that records its holder."""
        return self.cli(self.argv(key, extra=(
            "--join-set", "--now", NOW.isoformat(),
            "--running-from-proc", str(self.proc))))

    def saved(self):
        """Read the committed transaction, not the fixture's seed ledger."""
        return admission_reservations.read(str(self.root / "ledger.json"))

    def seed_reserved_head(self):
        """Seed an old-format reservation and work waiting behind its slot."""
        self.free_pool()
        self.join("head")
        self.ledger.reserve("head", "owner", "test", {}, NOW)
        self.ledger.body["reservations"]["head"]["holder"] = {
            "pid": os.getppid(), "start_time": "100"}
        self.join("next")
        self.publish()

    def test_join_set_records_the_launcher_identity(self):
        """Request/Fail, holder identity."""
        self.free_pool()
        self.assertEqual(self.join_cli("head"), (
            0, "admitted: test/m\nreservation: head\n", ""))
        self.assertEqual(self.saved().body["reservations"]["head"]["holder"],
                         {"pid": os.getppid(), "start_time": "100"})

    def test_dead_holder_is_released_by_the_next_decide(self):
        """Fail/ServedWhenFits."""
        self.seed_reserved_head()
        self.ledger.body["reservations"]["head"]["holder"] = {
            "pid": 987654, "start_time": "100"}
        self.publish()
        self.assertEqual(self.command(
            "decide", "--running-from-proc", str(self.proc)), (
                0, "reserved: next\n", "admission: decide event reading\n"))
        reservations = self.saved().body["reservations"]
        self.assertNotIn("head", reservations)
        self.assertEqual(reservations["next"]["holder"],
                         {"pid": os.getppid(), "start_time": "100"})

    def test_start_failed_releases_the_named_reservation_and_charge(self):
        """Fail releases slots and charges."""
        self.seed_reserved_head()
        self.ledger.body["reservations"]["head"]["charges"] = {
            "one": {"points": 2, "window_end": RESETS}}
        self.publish()
        self.assertEqual(self.command(
            "decide", "--event", "start-failed", "--reservation-id", "head",
            "--running-from-proc", str(self.proc)), (
                0, "reserved: next\n",
                "admission: decide event start-failed\n"))
        self.assertNotIn("head", self.saved().body["reservations"])
        self.assertEqual(self.saved().reserved("one"), 0)

    def test_start_failed_leaves_a_turns_reservation_to_its_drainer(self):
        """A turn's reservation is its drainer's, which may be running on it.

        The starter sends start-failed for any key it could not read, a
        turn's included; the event keeps the turn's slot and charge.
        """
        self.seed_reserved_head()
        head = self.ledger.body["reservations"]["head"]
        head.update(kind="turn", holder=None,
                    charges={"one": {"points": 2, "window_end": RESETS}})
        self.publish()
        self.assertEqual(self.command(
            "decide", "--event", "start-failed", "--reservation-id", "head",
            "--running-from-proc", str(self.proc)), (
                0, "", "admission: entry head is a turn's, left to its "
                "drainer\nadmission: decide event start-failed\n"))
        kept = self.saved().body["reservations"]["head"]
        self.assertEqual((kept["kind"], kept["holder"]), ("turn", None))
        self.assertEqual(self.saved().reserved("one"), 2)

    def test_reservation_hold_stamps_the_caller(self):
        """formal/admission_holder_release.tla:Stamp, from the command line.

        The caller is the parent process, as a join's holder is: the
        foreman the starter started, which then outlives the starter.
        """
        self.seed_reserved_head()
        self.holder_stat(4242, start="7")
        with mock.patch("os.getppid", return_value=4242):
            self.assertEqual(self.command(
                "reservation-hold", "--reservation-id", "head",
                "--running-from-proc", str(self.proc)), (0, "", ""))
        self.assertEqual(self.saved().body["reservations"]["head"]["holder"],
                         {"pid": 4242, "start_time": "7"})

    def test_reservation_hold_refuses_work_not_held_open(self):
        """A key released, completed or only waiting is not stamped.

        The run exits 1 and says why, so its foreman starts nothing; a
        caller that cannot be read is no answer, admission.NOT_CAPACITY.
        """
        self.seed_reserved_head()
        self.ledger.body["reservations"]["head"]["completed_at"] = (
            NOW.isoformat())
        self.publish()
        saved = (self.root / "ledger.json").read_bytes()
        for key in ("head", "next", "gone"):
            with self.subTest(key=key):
                self.assertEqual(self.command(
                    "reservation-hold", "--reservation-id", key,
                    "--running-from-proc", str(self.proc)), (
                        1, "", "admission: reservation %s is not held "
                        "open: no job may start on it\n" % key))
        with mock.patch("os.getppid", return_value=99999999):
            self.assertEqual(self.command(
                "reservation-hold", "--reservation-id", "head",
                "--running-from-proc", str(self.proc)), (
                    admission.NOT_CAPACITY, "", "admission: hold not "
                    "recorded (ValueError: reservation holder is gone)\n"))
        self.assertEqual((self.root / "ledger.json").read_bytes(), saved)

    def test_live_holder_keeps_its_slot_on_an_event(self):
        """Slot, no timeout for a start."""
        self.seed_reserved_head()
        self.ledger.body["reservations"]["head"]["holder"] = {
            "pid": os.getppid(), "start_time": "100"}
        self.publish()
        self.assertEqual(self.command(
            "decide", "--running-from-proc", str(self.proc)), (
                0, "", "admission: decide event reading\n"))
        self.assertIn("head", self.saved().body["reservations"])
        self.assertIn("next", self.saved().waiting())

    def test_reused_holder_pid_is_released(self):
        """Fail, identity is not just pid."""
        self.seed_reserved_head()
        self.ledger.body["reservations"]["head"]["holder"] = {
            "pid": os.getppid(), "start_time": "99"}
        self.publish()
        self.assertEqual(self.command(
            "decide", "--running-from-proc", str(self.proc))[1],
                         "reserved: next\n")
        self.assertNotIn("head", self.saved().body["reservations"])

    def test_join_set_releases_a_dead_holder_before_the_walk(self):
        """Fail/Request is one transaction."""
        self.seed_reserved_head()
        self.ledger.body["reservations"]["head"]["holder"] = {
            "pid": 987654, "start_time": "100"}
        self.publish()
        status, out, err = self.join_cli("later")
        self.assertEqual((status, out), (1, ""))
        self.assertIn("concurrency", err)
        self.assertEqual(set(self.saved().body["reservations"]), {"next"})
        self.assertEqual(set(self.saved().waiting()), {"later"})

    def test_a_plain_check_counts_the_slot_of_a_set_reservation(self):
        """Slot, NoConcurrencyOverrun.

        head is reserved and not started, on the one slot of pool one; a
        check outside the set (a session's turn, a deferred record's run)
        is refused that slot as a join is, and reserves nothing.
        """
        self.seed_reserved_head()
        status, out, err = self.cli(self.argv("plain", extra=(
            "--now", NOW.isoformat(), "--running-from-proc", str(self.proc))))
        self.assertEqual((status, out), (1, ""))
        self.assertIn("concurrency", err)
        self.assertEqual(set(self.saved().body["reservations"]), {"head"})

    def test_a_plain_check_without_a_proc_root_releases_a_dead_holder(self):
        """Fail, on every check.

        A session's turn and an Agent subagent check with no
        --running-from-proc, so the holders are read in /proc. head's
        holder is a pid above Linux's largest pid_max (2**22; proc(5),
        /proc/sys/kernel/pid_max), which no process has: head is
        released, and its slot with it.
        """
        self.seed_reserved_head()
        self.ledger.body["reservations"]["head"]["holder"] = {
            "pid": 2 ** 22 + 1, "start_time": "100"}
        self.publish()
        status, out, err = self.cli(self.argv("plain", extra=(
            "--now", NOW.isoformat())))
        self.assertEqual((status, out),
                         (0, "admitted: test/m\nreservation: plain\n"), err)
        self.assertNotIn("head", self.saved().body["reservations"])

    def test_completed_charge_is_not_released_with_a_dead_holder(self):
        """End/Read, not Fail after End."""
        self.seed_reserved_head()
        head = self.ledger.body["reservations"]["head"]
        head.update(holder={"pid": 987654, "start_time": "100"},
                    completed_at=NOW.isoformat(),
                    charges={"one": {"points": 2, "window_end": RESETS}})
        self.publish()
        self.assertEqual(self.command(
            "decide", "--running-from-proc", str(self.proc))[1],
                         "reserved: next\n")
        self.assertEqual(self.saved().reserved("one"), 2)

    def test_reserved_and_started_job_uses_one_slot(self):
        """Start/Slot count an entry once."""
        for flag in (("--reservation-id", "head"),
                     ("--reservation-id=head",)):
            with self.subTest(flag=flag):
                self.free_pool(concurrency=2)
                self.ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                self.join("head")
                self.ledger.reserve("head", "owner", "test", {}, NOW)
                self.join("next")
                directory = self.proc / "987653"
                directory.mkdir(exist_ok=True)
                (directory / "cmdline").write_bytes("\0".join((
                    "python3", "foreman.py", "--model", "test/m",
                    *flag)).encode() + b"\0")
                index = self.ledger.waiting()["next"]["argv"]
                index += ["--running-from-proc", str(self.proc)]
                self.publish()
                self.assertEqual(self.command("decide")[1],
                                 "reserved: next\n")
                self.assertEqual(set(self.saved().body["reservations"]),
                                 {"head", "next"})

    def test_a_job_admitted_at_its_join_uses_one_slot(self):
        """Start/Slot count an entry once.

        A join admitted at once leaves its foreman running with no
        --reservation-id: that process is the reservation's holder, so it
        is head's started job, and under a limit of 2 next still fits.
        """
        self.free_pool(concurrency=2)
        self.ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        self.join("head")
        self.ledger.reserve("head", "owner", "test", {}, NOW, holder={
            "pid": 987653, "start_time": "100"})
        self.join("next")
        self.holder_stat(987653)
        (self.proc / "987653" / "cmdline").write_bytes("\0".join((
            "python3", "foreman.py", "--model", "test/m")).encode() + b"\0")
        argv = self.ledger.waiting()["next"]["argv"]
        argv += ["--running-from-proc", str(self.proc)]
        self.publish()
        self.assertEqual(
            self.command("decide", "--running-from-proc", str(self.proc))[1],
            "reserved: next\n")
        self.assertEqual(set(self.saved().body["reservations"]),
                         {"head", "next"})

    def test_launches_not_yet_admitted_hold_no_slot(self):
        """formal/admission_one_slot.tla: the first of three admits (F1241).

        Two other foremen of the pool's model run, launched with this one
        and not yet admitted: they hold no reservation and carry none, so
        they hold no slot of the pool's one, and the join is admitted.
        """
        self.free_pool(concurrency=1)
        for pid in (987651, 987652):
            self.holder_stat(pid)
            (self.proc / str(pid) / "cmdline").write_bytes("\0".join((
                "python3", "foreman.py", "--model", "test/m",
                "--detach")).encode() + b"\0")
        self.assertEqual(self.join_cli("head"), (
            0, "admitted: test/m\nreservation: head\n", ""))

    def test_a_running_foreman_with_a_reservation_holds_the_slot(self):
        """formal/admission_one_slot.tla:NoOverAdmit, the slot held.

        The first launch admitted holds head, and its foreman carries
        it: the second waits on the pool's one slot.
        """
        self.free_pool(concurrency=1)
        self.assertEqual(self.join_cli("head")[0], 0)
        directory = self.proc / "987651"
        directory.mkdir()
        (directory / "cmdline").write_bytes("\0".join((
            "python3", "foreman.py", "--model", "test/m",
            "--reservation-id", "head")).encode() + b"\0")
        code, out, err = self.join_cli("next")
        self.assertEqual((code, out), (1, ""))
        self.assertIn("at its concurrency limit: 1 running", err)

    def test_a_foreman_admitted_by_check_holds_the_slot(self):
        """formal/admission_one_slot.tla:NoOverAdmit, the check's path.

        A run that may not wait (--no-defer, or one a sweep starts)
        is admitted by a plain check under a key its foreman keeps to
        itself: the foreman, admission's parent, carries no
        --reservation-id and holds no set entry. It runs, and another
        foreman's check on the pool's one slot is refused (F1241).
        """
        self.free_pool(concurrency=1)
        self.foremans_check("first")
        code, out, err = self.cli(self.argv("second", extra=(
            "--running-from-proc", str(self.proc))))
        self.assertEqual((code, out), (1, ""))
        self.assertIn("at its concurrency limit: 1 running", err)

    def foremans_check(self, key):
        """A foreman's check of a run that may not wait, admitted.

        The foreman is admission's parent, as foreman.py:
        _admission_checks runs it: it excludes itself and asks for
        --hold-slot."""
        (self.proc / str(os.getppid()) / "cmdline").write_bytes(
            b"python3\0foreman.py\0--model\0test/m\0--no-defer\0")
        code, out, _ = self.cli(self.argv(key, extra=(
            "--running-from-proc", str(self.proc),
            "--exclude-pid", str(os.getppid()), "--hold-slot")))
        self.assertEqual((code, out), (
            0, "admitted: test/m\nreservation: %s\n" % key))

    def test_a_foremans_own_key_does_not_hold_back_its_other_model(self):
        """A guard: a foreman's key holds no slot against its own check.

        The asking foreman's key of one model leaves the pool's one slot
        to its check of the next."""
        self.free_pool(concurrency=1)
        self.foremans_check("job-0")
        self.foremans_check("job-1")

    def test_a_dead_holders_key_a_running_foreman_carries_counts(self):
        """The asking foreman's keys are known by its identity, not its pid.

        A starter's launcher stamped a key and exited at once; the
        detached run that carries it holds the pool's one slot, as
        release_dead keeps it (F1202). The dead holder's pid is the
        asking foreman's, reused, at another start time: the check is
        refused.
        """
        self.free_pool(concurrency=1)
        self.ledger.body["reservations"]["started"] = {
            "owner": "owner", "provider": "test",
            "created_at": NOW.isoformat(), "charges": {},
            "slot_pools": ["one"], "kind": "launch",
            "holder": {"pid": os.getppid(), "start_time": "1"}}
        self.publish()
        directory = self.proc / "987651"
        directory.mkdir()
        (directory / "cmdline").write_bytes(
            b"python3\0foreman.py\0--model\0test/m\0"
            b"--reservation-id\0started\0")
        code, out, err = self.cli(self.argv("mine", extra=(
            "--running-from-proc", str(self.proc),
            "--exclude-pid", str(os.getppid()), "--hold-slot")))
        self.assertEqual((code, out), (1, ""))
        self.assertIn("at its concurrency limit: 1 running", err)

    def test_a_foremans_own_key_is_known_by_pid_and_start_time_alone(self):
        """A holder with more fields is still the asking foreman (F1260).

        Its key of one model records a holder with a field beyond pid and
        start time; the key is still its own and holds no slot against
        its check of the next (admission_reservations.holder_identity).
        """
        self.free_pool(concurrency=1)
        self.ledger.body["reservations"]["job-0"] = {
            "owner": "owner", "provider": "test",
            "created_at": NOW.isoformat(), "charges": {},
            "slot_pools": ["one"], "kind": "launch",
            "holder": {"pid": os.getppid(), "start_time": "100",
                       "extra": 1}}
        self.publish()
        self.foremans_check("job-1")

    def test_a_completed_key_of_a_live_foreman_holds_no_slot(self):
        """A guard: a completed key's foreman, still alive, counts no more.

        Foreman completes its keys as its job's cleanup ends, after every
        session; what is left of the process is its exit."""
        self.free_pool(concurrency=1)
        self.holder_stat(987651)
        self.ledger.body["reservations"]["done"] = {
            "owner": "owner", "provider": "test",
            "created_at": NOW.isoformat(), "charges": {},
            "completed_at": NOW.isoformat(), "slot_pools": ["one"],
            "holder": {"pid": 987651, "start_time": "100"}}
        self.publish()
        (self.proc / "987651" / "cmdline").write_bytes(
            b"python3\0foreman.py\0--model\0test/m\0--no-defer\0")
        code, out, _ = self.cli(self.argv("next", extra=(
            "--running-from-proc", str(self.proc))))
        self.assertEqual((code, out),
                         (0, "admitted: test/m\nreservation: next\n"))

    def test_a_dead_foremans_held_key_is_released(self):
        """A guard: a --hold-slot key whose foreman died holds no slot.

        No process carries it, so release_dead fails it and the next
        check is admitted."""
        self.free_pool(concurrency=1)
        self.ledger.body["reservations"]["gone"] = {
            "owner": "owner", "provider": "test",
            "created_at": NOW.isoformat(), "charges": {},
            "slot_pools": ["one"],
            "holder": {"pid": 987653, "start_time": "100"}}
        self.publish()
        code, out, _ = self.cli(self.argv("next", extra=(
            "--running-from-proc", str(self.proc))))
        self.assertEqual((code, out),
                         (0, "admitted: test/m\nreservation: next\n"))
        self.assertNotIn("gone", self.saved().body["reservations"])

    def test_a_bare_foreman_holds_no_slot_on_the_checks_path(self):
        """A guard: a foreman not yet admitted holds no slot of a check.

        A --no-defer foreman whose check is still to come holds and
        carries no reservation; another foreman's check is admitted."""
        self.free_pool(concurrency=1)
        self.holder_stat(987651)
        (self.proc / "987651" / "cmdline").write_bytes(
            b"python3\0foreman.py\0--model\0test/m\0--no-defer\0")
        self.foremans_check("first")

    def test_a_foreman_with_two_keys_counts_once(self):
        """A guard: a foreman holding a key per model counts once.

        It is one running job, so on a pool of two slots another check
        is admitted."""
        self.free_pool(concurrency=2)
        self.foremans_check("job-0")
        self.foremans_check("job-1")
        code, out, _ = self.cli(self.argv("other", extra=(
            "--running-from-proc", str(self.proc))))
        self.assertEqual((code, out),
                         (0, "admitted: test/m\nreservation: other\n"))

    def started_head(self, pools_toml, chain_model,
                     which=("--model", "test/m")):
        """head reserved one slot of pool one, and its foreman runs.

        The foreman process carries --reservation-id head and no --parent,
        so it is no screen; next, named by `which`, waits behind it on pool
        one. The one chain draws `chain_model` alone.
        """
        self.ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        shutil.rmtree(self.root / "proc", ignore_errors=True)
        (self.root / "chains.toml").write_text(
            '[dcfs-implementer]\nmodels = ["%s"]\n' % chain_model,
            encoding="utf-8")
        (self.root / "pools.toml").write_text(pools_toml, encoding="utf-8")
        self.proc = self.root / "proc"
        self.proc.mkdir(exist_ok=True)
        self.join("head")
        self.ledger.reserve("head", "owner", "test", {}, NOW, holder={
            "pid": os.getppid(), "start_time": "100"})
        self.holder_stat(os.getppid())
        self.join("next", which=which)
        directory = self.proc / "987653"
        directory.mkdir()
        (directory / "cmdline").write_bytes("\0".join((
            "python3", "foreman.py", "--model", "test/m",
            "--reservation-id", "head")).encode() + b"\0")
        self.publish()

    def test_a_started_job_keeps_its_slot_where_its_process_is_not_counted(
            self):
        """A reservation's slot is dropped only where its process counts.

        Start/Slot count a started entry
        once: the concurrency check counts a running process by provider
        and the screen rule counts only the screens, so a route-only pool,
        a providerless pool and a non-screen job on an unchained pool keep
        the reservation's slot, and next waits.
        """
        cells = {
            "route-only": SlotCell(
                pools=SESSION_POOL + 'routes = ["test/"]\nconcurrency = 1\n',
                reason="concurrency"),
            "providerless": SlotCell(
                pools=SESSION_POOL + "concurrency = 1\n",
                reason="concurrency", which=("--pool", "one")),
            "unchained": SlotCell(
                pools=SESSION_POOL + 'providers = ["test"]\n',
                reason="screen", chain_model="other/m"),
        }
        for name, cell in cells.items():
            with self.subTest(cell=name):
                self.started_head(cell.pools, cell.chain_model,
                                  which=cell.which)
                status, out, err = self.command(
                    "waiting", "--running-from-proc", str(self.proc))
                self.assertEqual((status, err), (0, ""))
                self.assertIn("waiting: next (launch): ", out)
                self.assertIn(cell.reason, out)
                self.assertNotIn("fits now", out)

    def test_a_started_job_counts_once_under_a_concurrency_limit(self):
        """A started job counted by provider is not counted by its slot too.

        Start/Slot: on a pool no chain
        draws, with a limit of 2, one started job that is no screen leaves
        room under the limit; its slot still stands for it under the
        screen rule, which counts only screens, so next waits on that.
        """
        self.started_head(
            SESSION_POOL + 'providers = ["test"]\nconcurrency = 2\n',
            "other/m")
        status, out, err = self.command(
            "waiting", "--running-from-proc", str(self.proc))
        self.assertEqual((status, err), (0, ""))
        self.assertIn(
            "waiting: next (launch): a screen is reserved on one, which no "
            "chain draws: one screen at a time per pool: refused\n", out)

    def test_a_started_job_outlives_the_starter_that_reserved_it(self):
        """A started reservation is kept after its starter exits (F1202).

        Fail applies to reserved or
        admitted work, never to running work: head's foreman runs with
        --reservation-id head, so the next decide keeps head's slot after
        the starter that reserved it (its holder) is gone, and next waits.
        """
        self.started_head(
            SESSION_POOL + 'providers = ["test"]\nconcurrency = 1\n',
            "test/m")
        self.holder_stat(os.getppid(), start="101")
        self.assertEqual(
            self.command("decide", "--running-from-proc", str(self.proc)),
            (0, "", "admission: decide event reading\n"))
        self.assertEqual(self.saved().body["reservations"]["head"]["holder"],
                         {"pid": os.getppid(), "start_time": "100"})
        self.assertIn("next", self.saved().waiting())

    def test_a_dead_starter_whose_job_never_ran_loses_its_reservation(self):
        """The counter-case: no foreman carries head's key, so it is failed.

        formal/admission_holder_release.tla:DeadReleased: the starter that
        reserved head exited and no running job carries head, so the next
        decide fails head and reserves next in its slot.
        """
        self.started_head(
            SESSION_POOL + 'providers = ["test"]\nconcurrency = 1\n',
            "test/m")
        shutil.rmtree(self.proc / "987653")
        self.holder_stat(os.getppid(), start="101")
        self.assertEqual(
            self.command("decide", "--running-from-proc", str(self.proc)),
            (0, "reserved: next\n", "admission: decide event reading\n"))
        self.assertNotIn("head", self.saved().body["reservations"])

    def test_a_launch_between_the_scan_and_the_holder_read_is_kept(self):
        """formal/admission_holder_release.tla:RunningKept, holders first.

        The patched scan returns the running jobs' keys as they were
        before the launch (none), and then head's foreman is launched and
        its starter exits. Were the running jobs read before the holders,
        the holder would then read dead and head be lost; decide reads the
        holders first, while the starter is alive, so head is kept. The
        launch is one step here: the starter waits for its job's exec
        before it may exit (the obligation of
        formal/admission_holder_release.tla:Exit: the starter does not exit
        between Fork and Exec), so no window between fork and exec is left
        to test.
        """
        self.started_head(
            SESSION_POOL + 'providers = ["test"]\nconcurrency = 1\n',
            "test/m")
        foreman = self.proc / "987653"
        cmdline = (foreman / "cmdline").read_bytes()
        shutil.rmtree(foreman)
        scan = admission.started_keys

        def launch_after_scan(proc_root):
            before = scan(proc_root)
            foreman.mkdir(exist_ok=True)
            (foreman / "cmdline").write_bytes(cmdline)
            self.holder_stat(os.getppid(), start="101")
            return before

        with mock.patch.object(admission, "started_keys",
                               side_effect=launch_after_scan):
            status = self.command(
                "decide", "--running-from-proc", str(self.proc))[0]
        self.assertEqual(status, 0)
        self.assertIn("head", self.saved().body["reservations"])
        self.assertIn("next", self.saved().waiting())

    def test_a_join_keeps_a_started_job_whose_starter_is_gone(self):
        """A join's own release keeps work a running foreman carries.

        Fail never applies to running
        work: head's starter is gone and its foreman runs, so the join of
        later keeps head, and later waits on the one slot.
        """
        self.started_head(
            SESSION_POOL + 'providers = ["test"]\nconcurrency = 1\n',
            "test/m")
        self.ledger.remove("next")
        self.publish()
        self.holder_stat(os.getppid(), start="101")
        status, out, err = self.join_cli("later")
        self.assertEqual((status, out), (1, ""))
        self.assertIn("concurrency", err)
        self.assertIn("head", self.saved().body["reservations"])
        self.assertIn("later", self.saved().waiting())

    def test_a_join_that_waits_leaves_the_work_it_admitted_unclaimed(self):
        """Work a waiting join reserves holds its slot until a decide.

        WalkStep: other arrived first and
        fits, so the join of key reserves it and key waits for the one
        slot. other is no process's yet: its holder is null until the next
        decide's caller claims it.
        """
        self.free_pool()
        self.join("other")
        self.publish()
        status, out, err = self.join_cli("key")
        self.assertEqual((status, out), (1, ""))
        self.assertIn("concurrency", err)
        self.assertIsNone(
            self.saved().body["reservations"]["other"]["holder"])
        self.assertIn("key", self.saved().waiting())

    def test_an_entry_a_join_admits_outlives_the_joiner(self):
        """Work a join's walk reserves is not the joiner's to lose (F1202).

        EventuallyServed: other waits and
        fits, and the join of key reserves both. key is the joiner's own;
        other is no process's yet, so when the joiner's caller exits the
        next decide keeps it, claims it for its own caller and prints it.
        """
        self.free_pool(concurrency=2)
        self.join("other")
        self.publish()
        self.assertEqual(self.join_cli("key"), (
            0, "admitted: test/m\nreservation: key\n", ""))
        self.holder_stat(os.getppid(), start="101")
        self.assertEqual(
            self.command("decide", "--running-from-proc", str(self.proc)),
            (0, "reserved: other\n", "admission: decide event reading\n"))
        reservations = self.saved().body["reservations"]
        self.assertNotIn("key", reservations)
        self.assertEqual(reservations["other"]["holder"],
                         {"pid": os.getppid(), "start_time": "101"})

    def test_a_turn_a_decide_reserves_outlives_its_caller(self):
        """A turn reserved by a sweep's decide is left unclaimed.

        The sweep that called decide exits; a turn is its drainer's to
        start (F1100), so it keeps no holder the next decide would find
        dead, and that decide keeps it.
        """
        self.free_pool()
        self.join("turn", kind="turn")
        self.publish()
        self.assertEqual(
            self.command("decide", "--running-from-proc", str(self.proc)),
            (0, "reserved: turn\n", "admission: decide event reading\n"))
        self.assertIsNone(
            self.saved().body["reservations"]["turn"]["holder"])
        self.holder_stat(os.getppid(), start="101")
        self.assertEqual(
            self.command("decide", "--running-from-proc", str(self.proc)),
            (0, "", "admission: decide event reading\n"))
        self.assertIsNone(
            self.saved().body["reservations"]["turn"]["holder"])

    def test_join_set_reuses_the_id_of_a_dead_holder(self):
        """A rejoin under the id of a dead holder's reservation is admitted.

        Fail/Request: the dead holder is
        released in the join's own transaction, before its judgement and
        its join.
        """
        self.free_pool()
        self.join("head")
        self.ledger.reserve("head", "owner", "test", {}, NOW, holder={
            "pid": 987654, "start_time": "100"})
        self.publish()
        self.assertEqual(self.join_cli("head"), (
            0, "admitted: test/m\nreservation: head\n", ""))
        self.assertEqual(self.saved().body["reservations"]["head"]["holder"],
                         {"pid": os.getppid(), "start_time": "100"})

    def test_join_set_reuses_the_id_of_an_expired_reservation(self):
        """A completed reservation whose window ended frees its id.

        Read/Request: the join reconciles
        its ledger before its judgement and its join, as check does.
        """
        self.free_pool()
        self.join("head")
        self.ledger.reserve("head", "owner", "test", {}, NOW, holder={
            "pid": os.getppid(), "start_time": "100"})
        self.ledger.body["reservations"]["head"].update(
            completed_at=NOW.isoformat(),
            charges={"one": {"points": 2, "window_end": NOW.isoformat()}})
        self.publish()
        self.assertEqual(self.join_cli("head"), (
            0, "admitted: test/m\nreservation: head\n", ""))

    def test_join_set_admits_on_a_zero_length_window_of_any_kind(self):
        """A zero-length window has no ceiling and no pace line.

        zero_windows gives a pool metered only by availability marks
        window_seconds = 0 (tools/agents/config/pools.toml's OpenCode free
        tier, a daily pool); _pool_answers asks such a pool for no
        reading, so admit holds it only by its physical checks, with no
        reading or with one over its ceiling and its pace line.
        """
        cases = {
            "daily, marks only, no reading": (
                'kind = "daily"\nmeter = "availability_mark"\n'
                'mark = "test"\n', []),
            "weekly, zero window, reading over": (
                'kind = "weekly"\ntarget = 95\nwindow_seconds = 0\n',
                [reading("free", 0, 99)]),
        }
        for name, (body, rows) in cases.items():
            with self.subTest(case=name):
                self.free_pool()
                (self.root / "pools.toml").write_text(
                    '[[pool]]\nname = "free"\nproviders = ["test"]\n'
                    'concurrency = 1\n' + body, encoding="utf-8")
                self.history = rows
                self.save_history()
                self.ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                self.publish()
                self.assertEqual(self.join_cli("x"), (
                    0, "admitted: test/m\nreservation: x\n", ""))

    def test_join_set_under_now_reads_no_later_reading(self):
        """A reading taken after --now is not yet taken, at every check.

        _pool_answers reads a pool at or before now (readings_at); so do
        the ceiling (budget_refusal) and the pace line (pace_refusal). One
        is at 60% at --now, under its ceiling and its pace line; a reading
        an hour later names no reset, is over its ceiling or is over its
        pace line, and the join is admitted all the same.
        """
        later = {
            "no reset": reading("one", -1, 60, resets=None),
            "over the ceiling": reading("one", -1, 99),
            "over the pace line": reading("one", -1, 66),
        }
        for name, row in later.items():
            with self.subTest(later=name):
                self.free_pool()
                (self.root / "pools.toml").write_text(
                    '[[pool]]\nname = "one"\nkind = "weekly"\n'
                    'providers = ["test"]\ntarget = 95\nconcurrency = 1\n',
                    encoding="utf-8")
                self.history = [reading("one", 0, 60), row]
                self.save_history()
                self.ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                self.publish()
                self.assertEqual(self.join_cli("x"), (
                    0, "admitted: test/m\nreservation: x\n", ""))

    def test_a_bad_window_length_is_refused_where_pools_are_read(self):
        """read_pools refuses a window_seconds that is not seconds.

        A bool (False == 0), a negative number or text is no window
        length, so no reader downstream sees one: check and the waiting
        set give no answer, naming the pools file.
        """
        for window in ("false", "-1", '"bad"'):
            with self.subTest(window=window):
                self.free_pool()
                (self.root / "pools.toml").write_text(
                    '[[pool]]\nname = "one"\nkind = "weekly"\n'
                    'providers = ["test"]\ntarget = 95\n'
                    'window_seconds = %s\n' % window, encoding="utf-8")
                self.ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                self.join("x")
                self.publish()
                status, out, err = self.cli(self.argv("y", extra=(
                    "--now", NOW.isoformat())))
                self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
                self.assertIn("cannot read the pools file", err)
                status, out, err = self.command(
                    "decide", "--running-from-proc", str(self.proc))
                self.assertEqual(status, 0, err)
                self.assertNotIn("reserved: x", out)
                status, out, err = self.command(
                    "waiting", "--running-from-proc", str(self.proc))
                self.assertEqual(status, 0, err)
                self.assertIn("no answer", out)
                self.assertIn("window_seconds", out)

    def judgement_cases(self):
        """The judgement table's rows: x's inputs and its one outcome.

        x draws pool one, which y draws alone, and pool bad, which only x
        draws, so x's inputs on bad leave y's judgement as it is.
        """
        fresh = reading("bad", 0, 10)
        session = 'kind = "session"\nwindow_seconds = 0\nconcurrency = %s\n'
        mark = json.dumps({"marks": {"xtest/m": {
            "until": RESETS, "reason": "fixture"}}})
        api_mark = mark.replace("xtest/m", "api/model")
        stale = (reading("bad", 30, 10),)
        cases = {
            "healthy": JudgementCase(CASE_FITS),
            "busy": JudgementCase(CASE_WAITS, bad=session % 1, running=True),
            "meter missing": JudgementCase(CASE_NO_ANSWER, rows=()),
            "meter stale": JudgementCase(CASE_NO_ANSWER, rows=stale),
            "meter resetless": JudgementCase(CASE_NO_ANSWER, rows=(
                {"pool": "bad", "when": fresh["when"], "used_pct": 10},)),
            # A reset within a window begins a new one (new_window_readings);
            # one a whole window ago or more has expired.
            "meter reset this window": JudgementCase(CASE_FITS, rows=(reading(
                "bad", 1, 10, resets=fresh["when"]),)),
            "meter expired": JudgementCase(CASE_NO_ANSWER, rows=(reading(
                "bad", 1, 10, resets="2026-10-28T12:00:00Z"),)),
            "when unreadable": JudgementCase(CASE_NO_ANSWER, rows=(
                dict(fresh, when="yesterday"),)),
            "when missing": JudgementCase(CASE_NO_ANSWER, rows=(
                {"pool": "bad", "used_pct": 10, "resets": RESETS},)),
            "when a number": JudgementCase(CASE_NO_ANSWER, rows=(
                dict(fresh, when=1),)),
            "used_pct missing": JudgementCase(CASE_NO_ANSWER, rows=(
                {"pool": "bad", "when": fresh["when"], "resets": RESETS},)),
            "used_pct a string": JudgementCase(CASE_NO_ANSWER, rows=(
                dict(fresh, used_pct="10"),)),
            "resets unreadable": JudgementCase(CASE_NO_ANSWER, rows=(
                dict(fresh, resets="soon"),)),
            "when naive": JudgementCase(CASE_NO_ANSWER, rows=(
                dict(fresh, when=fresh["when"].removesuffix("Z")),)),
            "resets naive": JudgementCase(CASE_NO_ANSWER, rows=(
                dict(fresh, resets=RESETS.removesuffix("Z")),)),
            "concurrency 0": JudgementCase(
                CASE_WAITS_HOLDING_NONE, bad=session % 0),
            "concurrency inf": JudgementCase(CASE_FITS, bad=session % "inf"),
            "bound -1": JudgementCase(CASE_NO_ANSWER, bound=-1),
            "marked": JudgementCase(CASE_WAITS_HOLDING_NONE, marks=mark),
            "marked, meter stale": JudgementCase(
                CASE_NO_ANSWER, marks=mark, rows=stale),
            "marked, bound -1": JudgementCase(
                CASE_NO_ANSWER, marks=mark, bound=-1),
            "marked, concurrency 1.5": JudgementCase(
                CASE_NO_ANSWER, marks=mark, bad=session % 1.5),
            "marks unreadable": JudgementCase(
                CASE_NO_ANSWER, marks="not json"),
            "api ledger refusing": JudgementCase(
                CASE_NO_ANSWER, model="api/model", api="refusing"),
            "marked, api ledger refusing": JudgementCase(
                CASE_NO_ANSWER, model="api/model", api="refusing",
                marks=api_mark),
            "api model of no pool": JudgementCase(
                CASE_NO_ANSWER, model="api/model", api="unpaced"),
            "marked, api model of no pool": JudgementCase(
                CASE_NO_ANSWER, model="api/model", api="unpaced",
                marks=api_mark),
        }
        for limit in ('"two"', "nan", "-1", "true", "0.5", "1.5"):
            cases["concurrency " + limit] = JudgementCase(
                CASE_NO_ANSWER, bad=session % limit)
        return cases

    def judgement_fixture(self, case):
        """Write one row's files.

        They are its pools, readings, chains, marks and ledgers and, for a
        busy pool, x's model running in the proc tree.
        """
        self.ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {}})
        shutil.rmtree(self.root / "proc", ignore_errors=True)
        self.free_pool()
        api = ["api"] if case.api == "refusing" else []
        (self.root / "pools.toml").write_text(
            '[[pool]]\nname = "one"\nkind = "weekly"\nproviders = %s\n'
            'target = 95\n[[pool]]\nname = "bad"\nproviders = %s\n%s' % (
                json.dumps(["test", "xtest", *api]),
                json.dumps(["xtest", *api]), case.bad),
            encoding="utf-8")
        self.history = [reading("one", 0, 60), *case.rows]
        self.save_history()
        (self.root / "chains.toml").write_text(
            '[dcfs-implementer]\nmodels = ["test/m", "xtest/m", '
            '"api/model"]\n', encoding="utf-8")
        marks = self.root / "marks-x.json"
        marks.unlink(missing_ok=True)
        if case.marks:
            marks.write_text(case.marks, encoding="utf-8")
        credit = self.root / "api.json"
        credit.write_text("{}", encoding="utf-8")
        poisoned = self.root / "api.json.poisoned"
        poisoned.unlink(missing_ok=True)
        if case.api == "refusing":
            poisoned.write_text("unaccounted spend", encoding="utf-8")
        if case.running:
            # A job a foreman's check admitted (--hold-slot): its foreman
            # carries no --reservation-id and is the holder of the
            # reservation the ledger holds open, through which alone it
            # counts (F1241).
            self.ledger.body["reservations"]["busy"] = {
                "owner": "o", "provider": "xtest",
                "created_at": NOW.isoformat(), "charges": {},
                "slot_pools": ["bad"],
                "holder": {"pid": 987650, "start_time": "100"}}
            self.holder_stat(987650)
            (self.proc / "987650" / "cmdline").write_bytes(
                b"python3\0foreman.py\0--model\0xtest/m\0")
        self.publish()

    def judgement_argv(self, case, key, join=False):
        """x's check under `case`, or y's (case None), stored or joined."""
        extra = []
        if case is not None:
            extra = ["--availability", str(self.root / "marks-x.json")]
            if case.api:
                extra += ["--api-ledger", str(self.root / "api.json")]
        if join:
            extra += ["--join-set", "--now", NOW.isoformat(),
                      "--running-from-proc", str(self.proc)]
        return self.argv(
            key, bound=case.bound if case is not None else 2, extra=extra,
            which=("--model", case.model if case is not None else "test/m"))

    def judged_by_join(self, case):
        """x's outcome when x joins, then y: (outcome, no-answer detail)."""
        self.judgement_fixture(case)
        path = self.root / "ledger.json"
        before = path.read_bytes()
        status, out, err = self.cli(self.judgement_argv(case, "x", True))
        if status == admission.NOT_CAPACITY:
            self.assertEqual((out, path.read_bytes()), ("", before))
            self.assertTrue(err.startswith("admission: no answer: "), err)
            return CASE_NO_ANSWER, err.removeprefix("admission: no answer: ")
        if status == 0:
            return CASE_FITS, None
        self.assertEqual(status, 1, err)
        status, out, err = self.cli(self.judgement_argv(None, "y", True))
        if status == 0:
            return CASE_WAITS_HOLDING_NONE, None
        self.assertEqual(err, "admission: waiting as entry y: blocked "
                         "behind x\n")
        return CASE_WAITS, None

    def judged_by_walk(self, case, command):
        """x's (outcome, no-answer detail) when `command` walks x and y.

        `command` is decide or waiting. decide shows only what it reserves,
        so it tells no answer from waiting holding none by neither: both
        leave y reserved as when x is absent (y_reserved_alone).
        """
        self.judgement_fixture(case)
        self.ledger.join("x", "owner", "launch", ["one", "bad"],
                         self.judgement_argv(case, "x"), NOW)
        self.ledger.join("y", "owner", "launch", ["one"],
                         self.judgement_argv(None, "y"), NOW)
        self.publish()
        status, out, err = self.command(
            command, "--running-from-proc", str(self.proc))
        self.assertEqual(status, 0, err)
        if command == "decide":
            reserved = out.splitlines()
            if "reserved: x" in reserved:
                return CASE_FITS, None
            if "reserved: y" in reserved or not self.y_reserved_alone(case):
                return CASE_WAITS_HOLDING_NONE, None
            return CASE_HELD, None
        reasons = dict(line.removeprefix("waiting: ").split(" (launch): ")
                       for line in out.splitlines())
        if reasons["x"] == "fits now":
            return CASE_FITS, None
        if reasons["x"].startswith("no answer: "):
            # x holds no pool: y is judged on its own pools alone.
            self.assertNotIn("behind x", reasons["y"])
            return CASE_NO_ANSWER, (
                reasons["x"].removeprefix("no answer: ") + "\n")
        if reasons["y"] == "fits now":
            return CASE_WAITS_HOLDING_NONE, None
        self.assertEqual(reasons["y"], "blocked behind x")
        return CASE_WAITS, None

    def y_reserved_alone(self, case):
        """Whether decide reserves y with no x, on `case`'s files.

        On a pool an api/ provider draws, y may wait on its own pace.
        """
        self.judgement_fixture(case)
        self.ledger.join("y", "owner", "launch", ["one"],
                         self.judgement_argv(None, "y"), NOW)
        self.publish()
        status, out, err = self.command(
            "decide", "--running-from-proc", str(self.proc))
        self.assertEqual(status, 0, err)
        return "reserved: y" in out.splitlines()

    def test_an_unpaced_probe_with_no_answer_walks_last(self):
        """A paced entry whose unpaced probe has no answer walks last.

        The probe with pacing off is _waiting_decision's, which tells a
        hard hold from a paced one; the entry has no answer, even when
        marked, and walks last.
        """
        reserve = admission_reservations.Ledger.reserve

        def refusing(ledger, key, *args, **kwargs):
            if key == "paced":
                raise ValueError("reservation holder is gone")
            return reserve(ledger, key, *args, **kwargs)

        for mark in (None, "fixture mark"):
            with self.subTest(mark=mark):
                self.ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                self.join("paced", 10, **{"class": 1})
                self.join("small", 1, **{"class": 2})
                if mark:
                    self.contexts["paced"]["mark"] = mark
                walked = []
                with mock.patch.object(admission_reservations.Ledger,
                                       "reserve", refusing):
                    reserved, reasons = admission.decide(
                        self.ledger, self.judge, NOW, walked=walked)
                self.assertEqual((walked, reserved), (
                    ["small", "paced"], ["small"]))
                self.assertEqual(reasons["paced"], "no answer: ValueError: "
                                 "reservation holder is gone")

    def test_join_set_on_a_live_reservation_id_has_no_answer(self):
        """A join reusing a live reservation's id has no answer.

        Request joins an absent entry; the
        join, its arguments the same, writes nothing.
        """
        self.free_pool()
        self.publish()
        argv = self.argv("again", extra=(
            "--join-set", "--now", NOW.isoformat(),
            "--running-from-proc", str(self.proc)))
        status, out, err = self.cli(argv)
        self.assertEqual(status, 0, err)
        path = self.root / "ledger.json"
        before = path.read_bytes()
        status, out, err = self.cli(argv)
        self.assertEqual((status, out, err), (
            admission.NOT_CAPACITY, "", "admission: no answer: ValueError: "
            "waiting id already reserved\n"))
        self.assertEqual(path.read_bytes(), before)

    def test_live_claims_rank_but_expired_claims_do_not(self):
        """PriorityOrder, live claims."""
        self.join("old", **{"class": 2})
        self.join("expired", work_claims=[{
            "owner": "x", "priority": 1, "expires_at": NOW.isoformat()}])
        self.join("live", work_claims=[{"owner": "x", "priority": 1}])
        self.assertEqual(self.walk()[0], ["live", "old", "expired"])

    def test_arrival_orders_equal_ranks_not_kind(self):
        """OwnTurnFirst; no kind tier."""
        for key, kind in (("launch", "launch"), ("turn", "turn"),
                          ("launch2", "launch"), ("turn2", "turn")):
            self.join(key, bound=1, kind=kind)
        self.assertEqual(self.walk()[0],
                         ["launch", "turn", "launch2", "turn2"])

    def test_cancel_withdraws_a_reservation_no_other_process_holds(self):
        """formal/admission_join_withdraw.tla:Withdraw.

        A join that gave no answer may have left its entry reserved, with
        no holder (another join's walk) or held by the caller; one cancel
        removes either, so no decision can reserve it after."""
        caller = admission_reservations.process_holder(os.getppid())
        self.join("free")
        self.join("mine")
        self.assertEqual(admission.decide(
            self.ledger, self.judge, NOW, caller)[0], ["free", "mine"])
        self.ledger.unclaim("free")
        self.publish()
        for key in ("free", "mine"):
            self.assertEqual(self.command("cancel", key), (0, "", ""), key)
        self.assertEqual(admission_reservations.read(
            str(self.root / "ledger.json")).body["reservations"], {})

    def test_cancel_withdraws_a_reserved_entry_of_no_pool(self):
        """An entry of no pool is reserved with no slot and no charge.

        Its reservation stays with its holder, so the caller's cancel
        withdraws it (exit 0), not "served"."""
        self.join("mine", pools=())
        self.assertEqual(admission.decide(
            self.ledger, self.judge, NOW,
            admission_reservations.process_holder(os.getppid()))[0],
            ["mine"])
        self.publish()
        self.assertEqual(self.command("cancel", "mine"), (0, "", ""))
        self.assertEqual(admission_reservations.read(
            str(self.root / "ledger.json")).body["reservations"], {})

    def test_cancel_leaves_a_reservation_another_process_holds(self):
        """formal/admission_join_withdraw.tla:Withdraw.

        Its holder, a starter, starts it: the caller is told it waits."""
        self.join("theirs")
        admission.decide(self.ledger, self.judge, NOW,
                         admission_reservations.process_holder(os.getpid()))
        self.publish()
        status, out, err = self.command("cancel", "theirs")
        self.assertEqual((status, out), (4, ""))
        self.assertIn("theirs is reserved by another process", err)
        self.assertIn("theirs", admission_reservations.read(
            str(self.root / "ledger.json")).body["reservations"])

    def test_cancel_answers_served_for_a_reservation_that_went(self):
        """formal/admission_join_withdraw.tla, Variant "tombstone".

        A decision marks each key it reserves, and the mark outlives the
        reservation: a cancel after the start failed, after its holder's
        end (Ledger.release_dead), or after the job ended, says the entry
        was served, never that it is gone."""
        empty = self.root / "proc"
        empty.mkdir()
        for end in ("fail", "holder's end", "complete"):
            with self.subTest(end=end):
                self.ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                self.join("k")
                admission.decide(
                    self.ledger, self.judge, NOW,
                    admission_reservations.process_holder(os.getpid()))
                if end == "fail":
                    self.ledger.fail("k")
                elif end == "holder's end":
                    # Under an empty /proc the holder has gone, and no
                    # running job carries k.
                    self.ledger.release_dead(str(empty), no_running_keys)
                    self.assertNotIn("k", self.ledger.body["reservations"])
                else:
                    self.ledger.complete("k", NOW)
                self.publish()
                status, out, err = self.command("cancel", "k")
                self.assertEqual((status, out), (5, ""))
                self.assertIn("entry k was served", err)

    def test_cancel_of_a_reservation_it_withdraws_drops_its_mark(self):
        """A key cancel withdraws was never served: no mark is left."""
        self.join("k")
        admission.decide(self.ledger, self.judge, NOW,
                         admission_reservations.process_holder(os.getppid()))
        self.publish()
        self.assertEqual(self.command("cancel", "k"), (0, "", ""))
        self.assertEqual(self.command("cancel", "k")[0], 1)

    def test_cancel_says_an_entry_it_finds_nowhere_is_gone(self):
        """cancel's exit 1 is said on stderr.

        Python exits 1 on an uncaught exception too, so a caller reads the
        entry as gone only from this line (foreman._withdraw)."""
        self.publish()
        self.assertEqual(self.command("cancel", "k"), (
            1, "", "admission: entry k is gone: not waiting, reserved or "
            "served\n"))

    def test_a_served_mark_ends_after_its_retention(self):
        """A served mark is kept at least EVENT_RETENTION, then dropped.

        Its charge's window ends 48 hours after the decision, inside
        EVENT_RETENTION, so the retention is what keeps it.
        """
        self.join("k")
        admission.decide(self.ledger, self.judge, NOW,
                         admission_reservations.process_holder(os.getpid()))
        self.ledger.fail("k")
        self.ledger.reconcile(NOW + admission_reservations.EVENT_RETENTION
                              - datetime.timedelta(seconds=1))
        self.assertIn("k", self.ledger.body["served"])
        self.ledger.reconcile(NOW + datetime.timedelta(days=30))
        self.assertNotIn("k", self.ledger.body["served"])

    def test_a_cancel_reads_a_served_mark_at_its_own_time(self):
        """A cancel after the mark's retention says the entry is gone.

        No check or decide reconciles the ledger in between, so the cancel
        itself judges the mark at its --now.
        """
        self.join("k")
        admission.decide(self.ledger, self.judge, NOW,
                         admission_reservations.process_holder(os.getpid()))
        self.ledger.fail("k")
        self.publish()
        for when, want in (
                (NOW + admission_reservations.EVENT_RETENTION
                 - datetime.timedelta(seconds=1), 5),
                (NOW + datetime.timedelta(days=30), 1)):
            with self.subTest(when=when):
                status, _, err = self.cli([
                    "cancel", "k", "--reservations",
                    str(self.root / "ledger.json"), "--now", when.isoformat()])
                self.assertEqual(status, want, err)

    def test_a_ledger_with_a_bad_served_mark_is_refused(self):
        for served in ([], {"k": "not a time"}, {"": NOW.isoformat()}):
            with self.subTest(served=served), self.assertRaises(ValueError):
                admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {},
                    "served": served})

    def test_cancel_whose_caller_has_gone_still_withdraws(self):
        """A cancel whose caller has gone still removes a waiting entry.

        The caller is read from --running-from-proc, as decide's is, and a
        caller that has gone holds nothing.
        """
        self.join("k")
        self.publish()
        empty = self.root / "proc"
        empty.mkdir()
        self.assertEqual(self.command(
            "cancel", "k", "--running-from-proc", str(empty)), (0, "", ""))
        self.assertEqual(admission_reservations.read(
            str(self.root / "ledger.json")).waiting(), {})

    def test_decide_prints_reserved_ids_once_and_records_event(self):
        """Decide/ServedWhenFits."""
        self.join("a")
        self.join("b")
        self.publish()
        status, out, err = self.command("decide")
        self.assertEqual((status, out), (0, "reserved: a\nreserved: b\n"))
        self.assertEqual(err, "admission: decide event reading\n")
        self.assertEqual(self.command("decide")[1], "")
        self.assertEqual(self.command("decide", "--event", "cancel"),
                         (0, "", "admission: decide event cancel\n"))

    def test_waiting_reads_holders_from_the_given_proc_root(self):
        """`waiting --running-from-proc ROOT` judges as decide does there."""
        self.free_pool()
        self.join("head")
        self.publish()
        self.holder_stat(99999999)
        with mock.patch("os.getppid", return_value=99999999):
            status, out, err = self.command(
                "waiting", "--running-from-proc", str(self.proc))
        self.assertEqual((status, out, err),
                         (0, "waiting: head (launch): fits now\n", ""))

    def test_unjudgeable_entry_holds_no_pool(self):
        """An entry that cannot be judged keeps its place, holding nothing.

        It is never admitted, and the work on its recorded pools is served
        (russ, 2026-11-21).
        """
        for fault in ("unknown-pool", "missing-file", "argv"):
            with self.subTest(fault=fault):
                self.ledger = admission_reservations.Ledger({
                    "version": 1, "reservations": {}, "breaches": {}})
                self.join("broken")
                entry = self.ledger.waiting()["broken"]
                arrival = entry["arrival"]
                if fault == "unknown-pool":
                    entry["argv"][1:3] = ["--pool", "gone"]
                    reason = "no pool named gone"
                elif fault == "missing-file":
                    index = entry["argv"].index("--pools") + 1
                    entry["argv"][index] = str(self.root / "gone.toml")
                    reason = "InputError: ('pools file', FileNotFoundError"
                else:
                    entry["argv"] += ["--not-a-check-flag"]
                    reason = "invalid stored check arguments"
                self.join("same")
                self.join("other", pools=("two",))
                self.ledger.waiting()["other"]["argv"][2] = "other/m"
                self.publish()
                status, out, err = self.command("decide")
                self.assertEqual(
                    (status, out), (0, "reserved: same\nreserved: other\n"))
                saved = admission_reservations.read(
                    str(self.root / "ledger.json"))
                self.assertEqual(saved.waiting()["broken"]["arrival"], arrival)
                status, out, err = self.command("waiting")
                self.assertEqual(status, 0)
                self.assertIn(reason, out)


class ReadPoolsTest(unittest.TestCase):

    def test_a_local_pool_without_ramp_keys_takes_the_seeds(self):
        # A local pools file replaces the seed's pool list whole; the ramp
        # (Main 411) must still reach the Claude week of russ's own file.
        with tempfile.TemporaryDirectory() as home:
            path = os.path.join(home, "pools.toml")
            with open(path, "w", encoding="utf-8") as f:
                f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                        'providers = ["claude"]\ntarget = 95\n'
                        'reserve = 10\n'
                        '[[pool]]\nname = "Flat"\nkind = "weekly"\n'
                        'providers = ["other"]\nramp_hours = 0\n')
            pools = {pool["name"]: pool for pool in admission.read_pools(path)}
        self.assertEqual((pools["Claude week"]["ramp_hours"],
                          pools["Claude week"]["ramp_target"],
                          pools["Claude week"]["reserve"]), (24, 99, 10))
        self.assertEqual(pools["Flat"]["ramp_hours"], 0)
        self.assertNotIn("ramp_target", pools["Flat"])

    def test_a_pools_file_of_malformed_tables_is_an_input_error(self):
        # Hamming (F974 3): the pools' readers index the tables, so a file
        # that is not a list of named tables is no answer, not a crash.
        for text in ('pool = "x"\n', 'pool = ["x"]\n',
                     '[[pool]]\nkind = "weekly"\n', '[[pool]]\nname = 3\n',
                     '[[pool]]\nname = "g"\nroutes = "agy/gemini"\n',
                     '[[pool]]\nname = "g"\nproviders = ["agy", 1]\n'):
            with self.subTest(text=text), \
                    tempfile.TemporaryDirectory() as home:
                path = os.path.join(home, "pools.toml")
                with open(path, "w", encoding="utf-8") as f:
                    f.write(text)
                with self.assertRaises(admission.InputError):
                    admission.read_pools(path)


class TurnTest(unittest.TestCase):
    """A coordinator's turn is admitted like any job: warm or cold names its
    job kind (--job-kind's default), never an exemption."""

    def test_main_takes_the_turn_flag(self):
        argv = ["check", "--pool", "Claude week", "--priority", "3",
                "--turn", "warm", "--cost-bound-points", "0"]
        with tempfile.TemporaryDirectory() as root:
            pools = os.path.join(root, "pools.toml")
            with open(pools, "w", encoding="utf-8") as f:
                f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                        'target = 95\n')
            history = os.path.join(root, "history.json")
            with open(history, "w", encoding="utf-8") as f:
                json.dump([reading("Claude week", 3, 54.0),
                           reading("Claude week", 0, 60.0)], f)
            code = admission.main(
                argv + ["--pools", pools, "--history", history, "--now",
                        "2026-11-04T12:00:00Z"], io.StringIO(), io.StringIO())

        self.assertEqual(code, 0)


class PaceTest(unittest.TestCase):
    """admit judges a pool with a window of a week or more by its line,
    and no shorter window (quota_refusal)."""

    def admit(self, used, pool=None, hours_left=48, **job):
        # 48 hours to the reset of a 168-hour week: the line is
        # 95 * 120 / 168 = 67.857.
        pool = pool or weekly("Gemini week")
        resets = (NOW + datetime.timedelta(hours=hours_left)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        history = [reading(pool["name"], 1, used, resets),
                   reading(pool["name"], 0, used, resets)]
        return admission.admit(
            pool, history, dict({"priority": 3}, **job), [], NOW)

    def test_one_job_is_admitted_at_the_start_of_a_window(self):
        # Main 630: the ChatGPT Plus week reset to 0.0% and Kleinrock's
        # 3.20-point job was refused against a pace line of 0.0%, which
        # passes 3.20 only after 3.2 * WEEK_HOURS / DEFAULT_TARGET hours.
        # pace_refusal compares the draw with the larger of the pace line
        # and the job's own bound, so one job fits at the reset.
        self.assertTrue(self.admit(0.0, hours_left=168,
                                   cost_bound_points=3.2).admitted)

    def test_a_window_whose_reset_keeps_moving_admits_one_job(self):
        # Main 645, the Concierge's 644: an unused rolling window starts
        # only on first use, so each reading of the ChatGPT Plus week
        # (0.0%) has its reset at the read time plus a week, the share of
        # the period gone stays 0 and so does the pace line. One job
        # still fits, and its spend starts the window.
        pool = weekly("ChatGPT Plus week")
        history = []
        for hours_ago in (3, 2, 1, 0):
            reset_at = NOW + datetime.timedelta(hours=168 - hours_ago)
            history.append(reading(pool["name"], hours_ago, 0.0,
                                   reset_at.strftime("%Y-%m-%dT%H:%M:%SZ")))
        decision = admission.admit(
            pool, history, {"priority": 3, "cost_bound_points": 3.2}, [],
            NOW)
        self.assertTrue(decision.admitted, decision.reason)

    def test_a_week_behind_its_line_admits(self):
        self.assertTrue(self.admit(60.0).admitted)

    def test_a_five_hour_window_is_not_paced(self):
        pool = {"name": "Gemini five-hour", "kind": "session"}
        self.assertTrue(self.admit(90.0, pool=pool, hours_left=4).admitted)

    def test_a_daily_pool_is_not_paced(self):
        # Half of its day gone, it would be ahead of a line at 47.5.
        pool = {"name": "OpenCode free tier", "kind": "daily",
                "period_hours": 24}
        self.assertTrue(self.admit(60.0, pool=pool, hours_left=12).admitted)

    def test_a_month_is_paced_over_its_window(self):
        # Half of a 30-day window gone: the line is 47.5.
        pool = {"name": "Ollama Pro month", "kind": "monthly", "target": 95,
                "window_days": 30}
        self.assertFalse(self.admit(50.0, pool=pool,
                                    hours_left=360).admitted)
        self.assertTrue(self.admit(45.0, pool=pool, hours_left=360).admitted)

    def test_period_hours_sets_the_length_of_the_line(self):
        pool = weekly("Gemini week", period_hours=96)
        # 48 of 96 hours left: the line is 47.5.
        self.assertFalse(self.admit(50.0, pool=pool).admitted)

    def test_a_deciding_review_of_class_1_is_not_paced(self):
        self.assertTrue(self.admit(69.0, deciding=True).admitted)
        self.assertTrue(self.admit(69.0, deciding=True, **{"class": 1})
                        .admitted)

    def test_a_deciding_review_of_any_class_is_not_paced(self):
        # The stopgap (F985 deletes it with pacing): a deciding review is
        # on a change's path to landing whatever its launcher's class.
        for cls in (2, 3):
            with self.subTest(cls=cls):
                decision = self.admit(69.0, deciding=True, **{"class": cls})
                self.assertTrue(decision.admitted, decision.reason)


class UnchainedPaceTest(unittest.TestCase):
    """A pool no model_chains entry draws, or whose chains are unknown,
    runs one screen at a time (russ, 2026-11-15); `check` reads the chain
    file each time."""

    POOL = ('[[pool]]\nname = "MiniMax week"\nkind = "weekly"\ntarget = 99\n'
            'providers = ["minimax-coding-plan"]\n')
    # Six days to the reset: the line is 99 * 24 / 168 = 14.1.
    RESETS = (NOW + datetime.timedelta(hours=144)).strftime(
        "%Y-%m-%dT%H:%M:%SZ")
    CHAINED = ('[dcfs-implementer]\n'
               'models = ["minimax-coding-plan/MiniMax-M3"]\n')

    def check(self, chains_text, root, extra=(), used=60.0):
        pools = os.path.join(root, "pools.toml")
        with open(pools, "w", encoding="utf-8") as f:
            f.write(self.POOL)
        history = os.path.join(root, "history.json")
        with open(history, "w", encoding="utf-8") as f:
            json.dump([reading("MiniMax week", 1, used, self.RESETS),
                       reading("MiniMax week", 0, used, self.RESETS)], f)
        chains = os.path.join(root, "chains.toml")
        if chains_text is not None:
            with open(chains, "w", encoding="utf-8") as f:
                f.write(chains_text)
        err = io.StringIO()
        code = admission.main(
            ["check", "--model", "minimax-coding-plan/MiniMax-M3",
             "--priority", "3", "--cost-bound-points", "0",
             "--pools", pools, "--history", history, "--chains", chains,
             "--availability", os.path.join(root, "marks.json"),
             "--reservations", os.path.join(root, "reservations.json"),
             "--now", "2026-11-04T12:00:00Z", *extra], io.StringIO(), err)
        return code, err.getvalue()

    # russ, 2026-11-15, relayed by Main in Main 466 to Erlang: "Knuth should
    # probably do one screen at a time per pool or he'll burn through all
    # the quota before any model passes".
    SCREEN = ["python3", "-I", "/x/foreman.py", "knuth-s1-u2", "/t", "p",
              "--single", "--model", "minimax-coding-plan/MiniMax-M3",
              "--parent", "F158"]

    def admit_beside(self, screens, **pool):
        pool = dict({"name": "MiniMax week", "kind": "weekly", "target": 99,
                     "providers": ["minimax-coding-plan"]}, **pool)
        history = [reading("MiniMax week", 1, 10.0, self.RESETS),
                   reading("MiniMax week", 0, 10.0, self.RESETS)]
        return admission.admit(
            pool, history, {"priority": 3, "running_screens": screens}, [],
            NOW)

    def test_a_second_screen_on_a_pool_no_chain_draws_is_refused(self):
        decision = self.admit_beside([["minimax-coding-plan/MiniMax-M3"]],
                                     chained=False)
        self.assertFalse(decision.admitted)
        self.assertIn("one screen at a time", decision.reason)
        self.assertIn("MiniMax week", decision.reason)

    def test_a_screen_on_another_pool_does_not_refuse(self):
        self.assertTrue(self.admit_beside([["ollama-cloud/kimi-k3"]],
                                          chained=False).admitted)

    def test_the_first_screen_on_a_pool_no_chain_draws_is_admitted(self):
        self.assertTrue(self.admit_beside([], chained=False).admitted)

    def test_a_pool_with_no_answer_about_the_chains_is_held_to_one(self):
        # Hamming, F976 Carbon seat f976i (message 481): an unreadable chain
        # file leaves `chained` unset, and that exempts from nothing.
        decision = self.admit_beside([["minimax-coding-plan/MiniMax-M3"]])
        self.assertFalse(decision.admitted)
        self.assertIn("one screen at a time", decision.reason)
        self.assertNotIn("which no chain draws", decision.reason)

    def test_a_pool_a_chain_draws_is_paced_not_held_to_one_screen(self):
        self.assertTrue(self.admit_beside([["minimax-coding-plan/MiniMax-M3"]],
                                          chained=True).admitted)

    def write_proc(self, proc, *argvs):
        for pid, argv in enumerate(argvs, start=11):
            os.makedirs(os.path.join(proc, str(pid)))
            with open(os.path.join(proc, str(pid), "cmdline"), "wb") as f:
                f.write("\0".join(argv).encode() + b"\0")

    def test_reserved_running_lists_the_foremen_open_keys_started(self):
        """The foremen that carry an open key or hold one (F1260).

        Not one whose key is completed, nor one that holds and carries
        none; an entry or a holder that is not an object starts none."""
        head = ["python3", "-I", "/x/foreman.py", "u", "/t", "p", "--single"]
        with tempfile.TemporaryDirectory() as proc:
            self.write_proc(
                proc, self.SCREEN + ["--reservation-id", "carried"],
                head + ["--model", "agy/gemini-x"],
                head + ["--model", "ollama-cloud/kimi-k3",
                        "--reservation-id", "done"],
                head + ["--model", "test/m", "--reservation-id", "junk"])
            with open(os.path.join(proc, "12", "stat"), "w",
                      encoding="utf-8") as f:
                f.write("12 (python3) S %s 12\n" % " ".join(["0"] * 18))
            running = admission.reserved_running({
                "carried": {}, "held": {"holder": {"pid": 12,
                                                   "start_time": "12"}},
                "done": {"completed_at": "2026-11-04T11:00:00+00:00"},
                "junk": 5, "bad": {"holder": 3}}, proc, set())
        self.assertEqual(sorted(running), sorted([
            ["minimax-coding-plan/MiniMax-M3"], ["agy/gemini-x"]]))

    def test_the_running_screens_are_the_foremen_of_knuths_screens(self):
        other = ["python3", "-I", "/x/foreman.py", "s", "/t", "p",
                 "--model", "minimax-coding-plan/MiniMax-M3"]
        # As argparse reads them (message 481): the last --parent wins.
        head = ["python3", "-I", "/x/foreman.py", "u", "/t", "p", "--single"]
        joined = head + ["--model", "ollama-cloud/kimi-k3", "--parent=F158"]
        overridden = self.SCREEN + ["--parent", "F999"]
        restored = head + ["--parent", "F999", "--parent", "F158", "--model",
                           "agy/gemini-x"]
        screens = [admission.job_entries(argv) for argv in (
            self.SCREEN, other, joined, overridden, restored)
                   if admission.is_screen(argv)]
        self.assertEqual(sorted(screens), sorted([
            ["minimax-coding-plan/MiniMax-M3"], ["ollama-cloud/kimi-k3"],
            ["agy/gemini-x"]]))

    def admitted_screen(self, root, key="screen"):
        """SCREEN as an admitted screen's, carrying --reservation-id `key`.

        `root`'s reservations.json holds the key open on the pool: a
        screen's foreman holds the pool's one screen place only through
        the reservation it holds or carries (F1260)."""
        with open(os.path.join(root, "reservations.json"), "w",
                  encoding="utf-8") as f:
            json.dump({"version": 1, "breaches": {}, "reservations": {key: {
                "owner": "o", "provider": "minimax-coding-plan",
                "created_at": "2026-11-04T11:00:00+00:00", "charges": {},
                "kind": "launch", "slot_pools": ["MiniMax week"],
                "holder": {"pid": 1, "start_time": "1"}}}}, f)
        return self.SCREEN + ["--reservation-id", key]

    def test_check_refuses_a_second_screen_on_a_pool_no_chain_draws(self):
        with tempfile.TemporaryDirectory() as root:
            proc = os.path.join(root, "proc")
            self.write_proc(proc, self.admitted_screen(root))
            code, err = self.check("", root, ["--running-from-proc", proc])
        self.assertEqual(code, 1)
        self.assertIn("one screen at a time", err)

    def test_an_unreadable_chain_file_still_holds_screens_to_one(self):
        # Below the pace line (10% with the line at 14.1), so only the
        # screen limit refuses (message 481).
        with tempfile.TemporaryDirectory() as root:
            proc = os.path.join(root, "proc")
            self.write_proc(proc, self.admitted_screen(root))
            code, err = self.check(None, root, ["--running-from-proc", proc],
                                   used=10.0)
        self.assertEqual(code, 1)
        self.assertIn("one screen at a time", err)


class PriorityClassTest(unittest.TestCase):
    """Classes remain fallback priority inputs, never budget allocations."""

    # 48 hours to the reset at 47 used.
    HISTORY = [reading("Claude week", 1, 47.0),
               reading("Claude week", 0, 47.0)]

    def admit(self, **job):
        return admission.admit(
            weekly(), self.HISTORY, dict({"priority": 3}, **job), [], NOW)

    def test_no_class_share_withholds_fit_work(self):
        for cls in (1, 2, 3, None):
            for deciding in (False, True):
                decision = self.admit(deciding=deciding, **{"class": cls})
                self.assertTrue(decision.admitted, (cls, deciding))

    def test_the_ceiling_binds_every_class_of_deciding_job(self):
        history = [reading("Claude week", 1, 95.0),
                   reading("Claude week", 0, 95.0)]
        for cls in (1, 2, 3):
            decision = admission.admit(
                weekly(), history, {"priority": 1, "deciding": True,
                                    "class": cls},
                [], NOW)
            self.assertFalse(decision.admitted, cls)

    def test_a_class_is_looked_up_by_name_and_unknown_is_class_3(self):
        table = {"knuth": 1, "hopper": 2}

        self.assertEqual(admission.class_of("Knuth", table), 1)
        self.assertEqual(admission.class_of("HOPPER", table), 2)
        self.assertEqual(admission.class_of("Somebody", table), 3)

    def test_a_coordinator_in_no_list_runs_turns_and_launches_as_one(self):
        # A coordinator the roster does not name runs its turns and its
        # workers' launches as one name in no class list, so with one class
        # (docs/plan/notes/f1100-waiting-set.md, "One class per name").
        # The argv comes from the two callers, with the runner faked.
        with tempfile.TemporaryDirectory() as tmp:
            files = foreman_session.Files(
                os.path.join(tmp, "foreman-999.session.json"))
            self.assertIsNone(foreman_session.coordinator_name(files.state))
            argvs = []

            def turn_runner(cmd, **_):
                argvs.append(cmd)
                return subprocess.CompletedProcess(cmd, 0, "admitted: m\n", "")

            def launch_runner(cmd, _environ, _what):
                argvs.append(cmd)
                return subprocess.CompletedProcess(
                    cmd, 0, "admitted: claude\n", ""), None

            # foreman_session.admission_refusal takes no runner: it calls
            # subprocess.run itself.
            with mock.patch.object(subprocess, "run", turn_runner):
                self.assertIsNone(foreman_session.admission_refusal(
                    files, {"backend": "opencode", "model": "m"}, [],
                    {"DCFS_ADMISSION_CMD": "admission"}, claims=[]))
            # The environment run_batch gives the runs a turn starts.
            environ = {"DCFS_DISPATCHER_STATE": files.state,
                       "DCFS_COORDINATOR":
                       foreman_session.turn_coordinator(files, [])}
            # foreman.admission_refusal takes no runner: it calls the
            # module's run_external itself.
            with mock.patch.object(foreman, "run_external", launch_runner):
                self.assertIsNone(foreman.admission_refusal(
                    ["admission"], ["claude"], 1, tmp, environ,
                    held=foreman.Unstarted(["admission"], environ)))
                del environ["DCFS_COORDINATOR"]  # a run started outside one
                self.assertIsNone(foreman.admission_refusal(
                    ["admission"], ["claude"], 1, tmp, environ,
                    held=foreman.Unstarted(["admission"], environ)))
        turn, launch, bare = [argv[argv.index("--coordinator") + 1]
                              for argv in argvs]
        table = admission.read_classes(admission.DEFAULT_CLASSES)
        unknown = admission.priority_class.UNKNOWN_CLASS
        self.assertEqual(admission.class_of(turn, table), unknown)
        self.assertEqual([launch, bare], [turn, turn])
        self.assertEqual(deferred_launch.launcher_class(
            {"env": {"DCFS_COORDINATOR": launch}}), unknown)

    def test_the_shipped_table_gives_every_roster_row_a_class(self):
        import tell
        with open(tell.DEFAULT_EFFORTS, encoding="utf-8") as f:
            roster = tell.foremen(f.read())
        table = admission.read_classes(admission.DEFAULT_CLASSES)

        self.assertGreaterEqual(len(roster), 21)
        for name in roster:
            self.assertIn(name, table, name)
        self.assertEqual(table["knuth"], 1)
        self.assertEqual(table["hopper"], 2)
        self.assertEqual(table["lamport"], 3)
        # Main, 2026-11-13 (F888): the owner of the starvation fix runs as
        # class 1 until that fix lands; F941 is that fix, so class 3 again.
        self.assertEqual(table["erlang"], 3)
        # Main, 2026-11-10 21:47 PST: the review-and-land queue serves
        # class-1 lands, and as class 3 its turns were deferred between GATEs.
        self.assertEqual(table["hamming"], 1)

    def test_a_table_that_cannot_be_read_is_no_answer(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "classes.toml")
            with open(path, "w", encoding="utf-8") as out:
                out.write("class1 = 7\n")

            with self.assertRaises(admission.InputError):
                admission.read_classes(path)
            with self.assertRaises(admission.InputError):
                admission.read_classes(os.path.join(tmp, "missing.toml"))

    def test_main_has_no_class_share_admission_allocation(self):
        with tempfile.TemporaryDirectory() as tmp:
            pools = os.path.join(tmp, "pools.toml")
            history = os.path.join(tmp, "history.json")
            with open(pools, "w", encoding="utf-8") as out:
                out.write('[[pool]]\nname = "Claude week"\n'
                          'kind = "weekly"\ntarget = 95\n'
                          'providers = ["claude"]\n')
            with open(history, "w", encoding="utf-8") as out:
                json.dump(self.HISTORY, out)
            argv = ["check", "--model", "claude", "--priority", "3",
                    "--cost-bound-points", "0",
                    "--pools", pools, "--history", history,
                    "--availability", os.path.join(tmp, "marks.json"),
                    "--now", "2026-11-04T12:00:00Z", "--deciding"]
            for coordinator, status in (("Knuth", 0), ("Hopper", 0),
                                        ("Lamport", 0), ("Nobody", 0)):
                refused = io.StringIO()
                self.assertEqual(
                    admission.main(
                        argv + ["--coordinator", coordinator],
                        io.StringIO(), refused), status, coordinator)
            self.assertEqual(
                admission.main(argv, io.StringIO(), io.StringIO()), 0)


class AdmitTest(unittest.TestCase):

    def admit(self, pool=None, history=None, job=None, running=()):
        job = {"priority": 3, **(job or {})}
        if history is None:
            history = [reading("Claude week", 1, 46.0),
                       reading("Claude week", 0, 47.0)]
        return admission.admit(pool or weekly(), history, job, list(running),
                               NOW)

    def test_a_job_under_the_ceiling_starts(self):
        self.assertTrue(self.admit().admitted)

    def test_a_steep_burn_does_not_withhold_fit_work(self):
        history = [reading("Claude week", 1, 40.0),
                   reading("Claude week", 0, 47.0)]

        decision = self.admit(history=history)

        self.assertTrue(decision.admitted)

    def test_a_reading_older_than_a_day_is_no_answer(self):
        decision = self.admit(history=[reading("Claude week", 30, 10.0)])

        self.assertFalse(decision.admitted)
        self.assertIn("no reading", decision.reason)

    def test_one_fresh_reading_is_enough(self):
        decision = self.admit(history=[reading("Claude week", 0, 47.0)])

        self.assertTrue(decision.admitted)


class ConcurrencyTest(unittest.TestCase):

    POOL = {"name": "Ollama Pro", "kind": "session", "concurrency": 3,
            "providers": ["ollama-cloud"]}

    def admit(self, running):
        return admission.admit(self.POOL, [], {"priority": 3}, running, NOW)

    def test_a_pool_under_its_limit_starts_the_job(self):
        self.assertTrue(self.admit(["ollama-cloud", "ollama-cloud"]).admitted)

    def test_a_pool_at_its_limit_refuses(self):
        decision = self.admit(["ollama-cloud"] * 3)

        self.assertFalse(decision.admitted)
        self.assertIn("concurrency", decision.reason)
        self.assertIn("Ollama Pro", decision.reason)

    def test_jobs_of_other_providers_do_not_count(self):
        self.assertTrue(self.admit(["yubaba"] * 5 + ["ollama-cloud"]).admitted)

    def test_a_session_pool_needs_no_reading(self):
        self.assertTrue(self.admit([]).admitted)

    def test_the_provider_of_a_model_is_the_part_before_the_slash(self):
        self.assertEqual(admission.provider_of("ollama-cloud/kimi-k3"),
                         "ollama-cloud")
        self.assertEqual(admission.provider_of("sonnet"), "claude")
        self.assertEqual(admission.provider_of("max/opus"), "claude")
        self.assertEqual(admission.provider_of("agy/gemini-x"), "agy")


class AgyRoutesTest(unittest.TestCase):
    """The agy pools are reached by the route of an entry, not a provider:
    agy serves the Gemini models and the Claude and GPT models from two
    weekly meters (F531; the Gemini panel ran at 2.8 points an hour against
    0.46 with nothing refusing)."""

    POOLS = [
        {"name": "Gemini week", "kind": "weekly", "target": 95,
         "routes": ["agy/gemini"]},
        {"name": "agy Claude/GPT week", "kind": "weekly", "target": 95,
         "routes": ["agy/claude", "agy/gpt"]}]
    # 159 hours to the reset at 26 used, three points in the last hour.
    RESETS = "2026-11-11T03:00:00Z"
    HOT = [reading("Gemini week", 1, 23.0, RESETS),
           reading("Gemini week", 0, 26.0, RESETS)]

    def names(self, entry):
        return [p["name"] for p in admission.pools_of(entry, self.POOLS)]

    def admit(self, entry, history, **job):
        [pool] = admission.pools_of(entry, self.POOLS)
        return admission.admit(
            pool, history, {"priority": 3, **job}, [], NOW)

    def test_a_route_prefix_reaches_the_pool_of_its_meter(self):
        self.assertEqual(self.names("agy/gemini-3.8-flash-high"),
                         ["Gemini week"])
        self.assertEqual(self.names("agy/gemini-4-argon-high"),
                         ["Gemini week"])
        self.assertEqual(self.names("agy/claude-opus-5-5-medium"),
                         ["agy Claude/GPT week"])
        self.assertEqual(self.names("agy/gpt-oss-120b-medium"),
                         ["agy Claude/GPT week"])

    def test_an_entry_outside_the_agy_routes_reaches_no_agy_pool(self):
        self.assertEqual(self.names("claude-opus-5-5"), [])
        self.assertEqual(self.names("ollama-cloud/gemini-x"), [])

    def test_a_hot_gemini_week_does_not_refuse_a_claude_job_of_agy(self):
        cold = [reading("agy Claude/GPT week", 1, 2.0, self.RESETS),
                reading("agy Claude/GPT week", 0, 2.0, self.RESETS)]

        self.assertTrue(self.admit("agy/gpt-oss-120b-medium",
                                   self.HOT + cold).admitted)

    def test_a_deciding_review_still_waits_for_a_concurrency_limit(self):
        pools = [dict(self.POOLS[0], concurrency=1, providers=["agy"])]

        decision = admission.admit(
            pools[0], self.HOT, {"priority": 1, "deciding": True},
            ["agy/gemini-y"], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("concurrency", decision.reason)


class ModelTest(unittest.TestCase):
    """A job is named by its model: the pools of its provider judge it."""

    POOLS = [
        {"name": "Claude week", "kind": "weekly", "target": 95,
         "providers": ["claude"]},
        {"name": "Claude session", "kind": "session",
         "providers": ["claude"]},
        {"name": "Ollama Pro", "kind": "session", "concurrency": 1,
         "providers": ["ollama-cloud"]},
        {"name": "Yubaba", "kind": "daily"}]

    def test_the_provider_of_a_claude_model_is_claude(self):
        self.assertEqual(admission.provider_of("claude-opus-5-5"), "claude")
        self.assertEqual(admission.provider_of("opencode-go/kimi-k3"),
                         "opencode-go")

    def test_a_model_belongs_to_the_pools_that_list_its_provider(self):
        names = [p["name"] for p in
                 admission.pools_of("claude-opus-5-5", self.POOLS)]

        self.assertEqual(names, ["Claude week", "Claude session"])

    def check(self, model):
        with tempfile.TemporaryDirectory() as tmp:
            pools = os.path.join(tmp, "pools.toml")
            with open(pools, "w", encoding="utf-8") as out:
                out.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                          'target = 95\nproviders = ["claude"]\n\n'
                          '[[pool]]\nname = "Claude session"\n'
                          'kind = "session"\nproviders = ["claude"]\n')
            err = io.StringIO()
            code = admission.main(
                ["check", "--model", model, "--priority", "3",
                 "--cost-bound-points", "0", "--pools", pools,
                 "--history", os.path.join(tmp, "history.json"),
                 "--availability", os.path.join(tmp, "marks.json"),
                 "--reservations", os.path.join(tmp, "reservations.json"),
                 "--now", "2026-11-04T12:00:00Z"], io.StringIO(), err)
        return code, err.getvalue()

    def test_a_model_of_no_pool_is_admitted(self):
        self.assertEqual(self.check("yubaba/qwen3.8-27b"), (0, ""))

    def test_running_models_come_from_foreman_command_lines(self):
        with tempfile.TemporaryDirectory() as proc:
            for pid, argv in (
                    ("11", ["python3", "-I", "/x/foreman.py", "s", "/l", "p",
                            "--model", "ollama-cloud/kimi-k3"]),
                    ("12", ["python3", "foreman.py", "--model=claude-x",
                            "--review-backend", "opencode",
                            "--review-model", "ollama-cloud/glm"]),
                    ("13", ["python3", "other.py", "--model", "claude-y"]),
                    ("14", ["python3", "-I", "/x/foreman.py", "--model",
                            "ollama-cloud/self"])):
                os.makedirs(os.path.join(proc, pid))
                with open(os.path.join(proc, pid, "cmdline"), "wb") as f:
                    f.write("\0".join(argv).encode() + b"\0")
            os.makedirs(os.path.join(proc, "self"))

            jobs = admission.running_models(proc, {14})

        # One entry per process, not per flag.
        self.assertEqual(sorted(jobs), [
            ["max/claude-x", "ollama-cloud/glm"],
            ["ollama-cloud/kimi-k3"]])

    def test_a_process_with_two_models_of_a_pool_counts_once(self):
        pool = {"name": "Ollama Pro", "concurrency": 2,
                "providers": ["ollama-cloud"]}
        jobs = [["ollama-cloud/a", "ollama-cloud/b"]]

        self.assertIsNone(admission.concurrency_refusal(pool, jobs))

    def test_a_time_names_its_timezone(self):
        """A time without a timezone is not read in the host's.

        --now and a reading's times mean the same on every machine.
        """
        self.assertEqual(admission.parse_time("2026-11-04T12:00:00Z"),
                         datetime.datetime(2026, 11, 4, 12,
                                           tzinfo=datetime.timezone.utc))
        with self.assertRaises(ValueError):
            admission.parse_time("2026-11-04T12:00:00")

    def test_a_fractional_limit_is_not_a_count(self):
        """A limit of 1.5 refuses instead of admitting a second job.

        The waiting set reads it so too.
        """
        pool = {"name": "Ollama Pro", "concurrency": 1.5,
                "providers": ["ollama-cloud"]}

        self.assertEqual(
            admission.concurrency_refusal(pool, [["ollama-cloud/a"]]),
            "pool Ollama Pro has a concurrency limit that is not a count "
            "(1.5): refused")

    def test_the_backend_of_a_process_names_its_pool_provider(self):
        with tempfile.TemporaryDirectory() as proc:
            for pid, argv in (
                    ("11", ["python3", "-I", "/x/foreman.py", "--backend",
                            "agy", "--model", "gemini-x"]),
                    ("12", ["python3", "-I", "/x/foreman.py", "--model",
                            "opus"])):
                os.makedirs(os.path.join(proc, pid))
                with open(os.path.join(proc, pid, "cmdline"), "wb") as f:
                    f.write("\0".join(argv).encode() + b"\0")

            jobs = admission.running_models(proc, set())

        self.assertEqual(sorted(jobs), [
            ["agy/gemini-x", "agy/gemini-x"], ["max/opus"]])

    def jobs_of(self, *argv):
        with tempfile.TemporaryDirectory() as proc:
            os.makedirs(os.path.join(proc, "11"))
            with open(os.path.join(proc, "11", "cmdline"), "wb") as f:
                f.write("\0".join(
                    ["python3", "-I", "/x/foreman.py", *argv]).encode()
                    + b"\0")
            return admission.running_models(proc, set())

    def test_the_backend_is_resolved_as_foreman_does(self):
        # The review backend defaults to agy; auto takes a bare name that
        # is not Claude's to agy; a slash is opencode's.
        self.assertEqual(
            self.jobs_of("--model", "opus", "--review-model", "gemini-3-pro"),
            [["max/opus", "agy/gemini-3-pro"]])
        self.assertEqual(self.jobs_of("--model", "gemini-3-pro"),
                         [["agy/gemini-3-pro", "agy/gemini-3-pro"]])
        self.assertEqual(
            self.jobs_of("--backend", "agy", "--review-backend", "claude",
                         "--review-model", "sonnet", "--model", "g-1"),
            [["agy/g-1", "max/sonnet"]])
        # An agy review of a worker that is not agy's needs --review-model:
        # foreman refuses the run without it, so none is counted.
        self.assertEqual(self.jobs_of("--model", "p/m"), [["p/m"]])
        self.assertEqual(
            self.jobs_of("--model", "p/m", "--review-backend", "opencode"),
            [["p/m", "p/m"]])

    def test_a_single_run_has_no_review_entry(self):
        self.assertEqual(self.jobs_of("--single", "--model", "g-1"),
                         [["agy/g-1"]])
        self.assertEqual(
            self.jobs_of("--read-only", "--single", "--model", "opus"),
            [["max/opus"]])

    def test_a_context_suffix_does_not_hide_a_route_mark(self):
        self.assertEqual(admission.mark_entry("opus[1m]"), "max/opus")
        self.assertEqual(admission.mark_entry("claude"), "max/claude")

    def test_providers_are_compared_in_lower_case(self):
        pool = {"name": "P", "concurrency": 1, "providers": ["Ollama-Cloud"]}

        reason = admission.concurrency_refusal(pool, [["ollama-cloud/a"]])

        self.assertIn("concurrency limit", reason)

    def test_a_route_mark_refuses_a_bare_claude_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            marks = os.path.join(tmp, "marks.json")
            with open(marks, "w", encoding="utf-8") as f:
                json.dump({"marks": {"max": {
                    "until": None, "reason": "weekly 4% left"}}}, f)

            why = admission.mark_refusal("opus", marks, True, NOW)

        self.assertIn("weekly 4% left", why)

    def test_an_agy_model_mark_refuses_the_agy_entry(self):
        with tempfile.TemporaryDirectory() as tmp:
            marks = os.path.join(tmp, "marks.json")
            with open(marks, "w", encoding="utf-8") as f:
                json.dump({"marks": {"agy/gemini-x": {
                    "until": None, "reason": "quota"}}}, f)

            why = admission.mark_refusal("agy/gemini-x", marks, True, NOW)

        self.assertIn("quota", why)


class CommandTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.pools = os.path.join(tmp.name, "pools.toml")
        self.history = os.path.join(tmp.name, "pools_history.json")
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                    'target = 95\n\n[[pool]]\nname = "Ollama Pro"\n'
                    'kind = "session"\nconcurrency = 1\n'
                    'providers = ["ollama-cloud"]\n')
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump([reading("Claude week", 1, 46.0),
                       reading("Claude week", 0, 47.0)], f)

    def run_main(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--now", "2026-11-04T12:00:00Z", "--cost-bound-points", "0",
             *argv], out, err)
        return code, out.getvalue(), err.getvalue()

    def test_an_admitted_job_exits_zero(self):
        code, out, err = self.run_main("--pool", "Claude week",
                                       "--priority", "3")

        self.assertEqual((code, err), (0, ""))
        self.assertIn("admitted", out)

    def test_a_flag_of_a_rule_before_the_quota_rule_is_unrecognized(self):
        # F1276: check no longer accepts the flags of the rules before
        # the quota rule; an unknown flag is an error, exit 2.
        for flag in ("--queued-at", "--queued", "--dispatching-turn",
                     "--cost-bound-points", "--cost-measurements",
                     "--work-expiry", "--service-seconds",
                     "--queued-from-sessions", "--session-state",
                     "--chain-from", "--efforts", "--deferred-launches"):
            with self.subTest(flag=flag):
                out, err = io.StringIO(), io.StringIO()
                with self.assertRaises(SystemExit) as raised:
                    self.run_main("--pool", "Claude week", "--priority",
                                  "3", flag, "x")
                self.assertEqual(raised.exception.code, 2)
                self.assertIn("unrecognized arguments", err.getvalue())

    def test_the_running_providers_are_counted(self):
        code, _, err = self.run_main(
            "--pool", "Ollama Pro", "--priority", "3",
            "--running", "ollama-cloud/kimi-k3")

        self.assertEqual(code, 1)
        self.assertIn("concurrency", err)

    def test_a_model_is_judged_by_the_pools_of_its_provider(self):
        with open(self.pools, "a", encoding="utf-8") as f:
            f.write('\n[[pool]]\nname = "Ollama Pro"\nkind = "session"\n'
                    'concurrency = 1\nproviders = ["ollama-cloud"]\n')
        code, _, err = self.run_main(
            "--model", "ollama-cloud/kimi-k3", "--priority", "3",
            "--running", "ollama-cloud/glm")

        self.assertEqual(code, 1)
        self.assertIn("concurrency", err)

    def test_a_partial_local_pools_file_keeps_the_seed_pools(self):
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('lane_roots = ["~/x"]\n')

        code, _, err = self.run_main(
            "--model", "ollama-cloud/x", "--priority", "3",
            "--running", "ollama-cloud/a", "--running", "ollama-cloud/b",
            "--running", "ollama-cloud/c")

        self.assertEqual(code, 1)
        self.assertIn("concurrency", err)

    def yubaba(self, readings):
        """Yubaba as the live pools file has it (one slot, metered only by
        availability marks, no window length set), with `readings`."""
        with open(self.pools, "a", encoding="utf-8") as f:
            f.write('\n[[pool]]\nname = "Yubaba"\nkind = "session"\n'
                    'meter = "availability_mark"\nmark = "yubaba"\n'
                    'concurrency = 1\nproviders = ["yubaba"]\n')
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump(readings, f)

    def test_a_local_pool_is_admitted_under_its_concurrency(self):
        # Main 485 (F979): a local pool is a zero-length window, so only
        # its concurrency and marks bind; a reading without a reset, or
        # none at all, is no reason to refuse.
        for readings in ([], [reading("Yubaba", 0, 0.0, resets=None)]):
            with self.subTest(readings=readings):
                self.yubaba(readings)

                code, out, err = self.run_main(
                    "--model", "yubaba/c3d-qwen3.8-27b", "--priority", "3")

                self.assertEqual((code, err), (0, ""))
                self.assertIn("admitted", out)

    def test_a_local_pool_still_refuses_past_its_concurrency(self):
        self.yubaba([reading("Yubaba", 0, 0.0, resets=None)])

        code, _, err = self.run_main(
            "--model", "yubaba/c3d-qwen3.8-27b", "--priority", "3",
            "--running", "yubaba/c3d-qwen3.8-27b")

        self.assertEqual(code, 1)
        self.assertIn("concurrency", err)

    def test_a_zero_length_window_needs_no_reading(self):
        with open(self.pools, "a", encoding="utf-8") as f:
            f.write('\n[[pool]]\nname = "Instant"\nkind = "session"\n'
                    'meter = "backing"\nwindow_seconds = 0\n'
                    'providers = ["instant"]\n')

        code, _, err = self.run_main(
            "--model", "instant/m", "--priority", "3")

        self.assertEqual((code, err), (0, ""))

    def test_a_missing_pools_file_is_no_answer_and_refuses(self):
        os.remove(self.pools)

        code, _, err = self.run_main("--model", "claude-opus-5-5",
                                     "--priority", "3")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("pools", err)

    def test_excluded_pids_are_not_counted(self):
        with tempfile.TemporaryDirectory() as proc:
            os.makedirs(os.path.join(proc, "21"))
            with open(os.path.join(proc, "21", "cmdline"), "wb") as f:
                f.write(b"python3\0-I\0/x/foreman.py\0--model\0"
                        b"ollama-cloud/a\0")

            code, _, err = self.run_main(
                "--model", "ollama-cloud/b", "--priority", "3",
                "--running-from-proc", proc, "--exclude-pid", "21")

        self.assertEqual((code, err), (0, ""))

    def test_an_unknown_pool_is_no_answer_and_refuses(self):
        code, _, err = self.run_main("--pool", "Nope", "--priority", "3")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("no pool named Nope", err)

    def test_a_now_naming_no_timezone_is_no_answer_and_refuses(self):
        """Every command refuses a --now without a timezone, or empty.

        It is not read in the host's, nor taken for no --now: exit 3
        (NOT_CAPACITY), not exit 1, which foreman.py reads as a full pool.
        """
        root = os.path.dirname(self.pools)
        ledger = os.path.join(root, "ledger.json")
        check = ["check", "--pool", "Claude week", "--priority", "3",
                 "--pools", self.pools, "--history", self.history,
                 "--reservations", ledger]
        commands = {
            "check": check,
            "check --join-set": [*check, "--join-set"],
            "decide": ["decide", "--reservations", ledger],
            "waiting": ["waiting", "--reservations", ledger],
            "cancel": ["cancel", "x", "--reservations", ledger],
            "reservation-complete": ["reservation-complete",
                                     "--reservation-id", "x",
                                     "--reservations", ledger],
            "reservation-report": ["reservation-report",
                                   "--reservations", ledger],
        }
        cases = [(name, argv, now) for name, argv in commands.items()
                 for now in ("2026-11-04T12:00:00", "")]
        for name, argv, now in cases:
            with self.subTest(command=name, now=now):
                out, err = io.StringIO(), io.StringIO()
                code = admission.main([*argv, "--now", now], out, err)

                self.assertEqual((code, out.getvalue()),
                                 (admission.NOT_CAPACITY, ""))
                self.assertIn("--now", err.getvalue())
                self.assertNotIn("Traceback", err.getvalue())
                self.assertFalse(os.path.exists(ledger))

    def test_a_history_not_a_list_of_readings_is_no_answer(self):
        """A history that is not a list of readings refuses, exit 3."""
        shapes = {"an object": {}, "null": None,
                  "a null reading": [reading("Claude week", 0, 47.0), None],
                  "a number": [reading("Claude week", 0, 47.0), 1]}
        for name, body in shapes.items():
            with self.subTest(history=name):
                with open(self.history, "w", encoding="utf-8") as f:
                    json.dump(body, f)

                code, out, err = self.run_main("--pool", "Claude week",
                                               "--priority", "3")

                self.assertEqual((code, out), (admission.NOT_CAPACITY, ""))
                self.assertIn("history", err)
                self.assertNotIn("Traceback", err)

    def test_a_reading_that_is_not_an_object_is_unreadable(self):
        """pool_readings refuses a history element that is no reading."""
        for element in (None, 1, "x", []):
            with self.subTest(element=element):
                with self.assertRaises(ValueError):
                    admission.pool_readings(
                        [reading("Claude week", 0, 47.0), element],
                        "Claude week")

    def test_an_unreadable_history_is_no_answer_and_refuses(self):
        with open(self.history, "w", encoding="utf-8") as f:
            f.write("not json")

        code, _, err = self.run_main("--pool", "Claude week",
                                     "--priority", "3")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("history", err)


POOL = "Anthropic API credit"
NEXT_MONTH = "2026-12-10T00:00:00Z"


LINE_NOW = datetime.datetime(2026, 12, 15, 0, 0,
                             tzinfo=datetime.timezone.utc)
LINE_WEEK = {"name": "Claude week", "kind": "weekly"}
LINE_SESSION = {"name": "Gemini five-hour", "kind": "session"}
LINE_DAILY = {"name": "Cloudflare Workers AI daily", "kind": "daily"}


def line_reading(used, resets_in_hours, age_minutes=5, now=None):
    now = now or LINE_NOW
    when = now - datetime.timedelta(minutes=age_minutes)
    return {"when": when.isoformat(),
            "used_pct": used,
            "resets": None if resets_in_hours is None else (
                now + datetime.timedelta(hours=resets_in_hours)).isoformat()}


def judged(pool, rows, coordinator=False, now=LINE_NOW):
    """quota_refusal of `pool` on its line_reading in `rows`.

    The rows are given the pool's name, as its readings in a history.
    """
    history = [dict(row, pool=pool["name"]) for row in rows]
    return admission.quota_refusal(
        pool, admission.line_reading(history, pool["name"], now),
        coordinator, now)


class QuotaLineTest(unittest.TestCase):

    def test_line_is_the_share_of_the_window_gone(self):
        resets = (LINE_NOW + datetime.timedelta(hours=84)).isoformat()
        self.assertAlmostEqual(
            admission.line_at(LINE_WEEK, resets, LINE_NOW), 49.5)

    def test_line_ends_at_line_end(self):
        self.assertAlmostEqual(
            admission.line_at(LINE_WEEK, LINE_NOW.isoformat(), LINE_NOW),
            admission.LINE_END)

    def test_line_starts_at_zero(self):
        resets = (LINE_NOW + datetime.timedelta(hours=168)).isoformat()
        self.assertAlmostEqual(
            admission.line_at(LINE_WEEK, resets, LINE_NOW), 0.0)

    def test_period_hours_overrides_the_kind(self):
        pool = dict(LINE_WEEK, period_hours=100)
        resets = (LINE_NOW + datetime.timedelta(hours=50)).isoformat()
        self.assertAlmostEqual(admission.line_at(pool, resets, LINE_NOW), 49.5)


class QuotaLineWorkerTest(unittest.TestCase):

    def test_under_the_line_is_admitted(self):
        self.assertIsNone(
            judged(LINE_WEEK, [line_reading(40, 84)]))

    def test_at_the_line_is_admitted(self):
        self.assertIsNone(
            judged(LINE_WEEK, [line_reading(49.5, 84)]))

    def test_over_the_line_is_refused_and_says_when_it_opens(self):
        why = judged(LINE_WEEK, [line_reading(60, 84)])
        self.assertIn("Claude week is at 60.0%, over its line of 49.5%", why)
        # 60 of 99 is 60.6% of the week: 101.8 h in, 17.8 h from now.
        self.assertIn("it opens about 2026-12-15T17:49Z", why)

    def test_a_window_start_admits(self):
        self.assertIsNone(
            judged(LINE_WEEK, [line_reading(0, 168)]))

    def test_no_reading_admits(self):
        self.assertIsNone(judged(LINE_WEEK, []))

    def test_an_ended_window_is_a_new_one_at_zero(self):
        self.assertIsNone(
            judged(LINE_WEEK, [line_reading(100, -1)]))

    def test_a_reading_not_yet_taken_is_not_read(self):
        later = line_reading(90, 84, age_minutes=-10)
        self.assertIsNone(judged(LINE_WEEK, [later]))

    def test_the_latest_reading_judges(self):
        rows = [line_reading(90, 84, age_minutes=60), line_reading(40, 84)]
        self.assertIsNone(judged(LINE_WEEK, rows))
        rows = [line_reading(40, 84, age_minutes=60), line_reading(90, 84)]
        self.assertIsNotNone(judged(LINE_WEEK, rows))

    def test_of_two_readings_taken_at_once_the_later_listed_judges(self):
        rows = [line_reading(40, 84), line_reading(90, 84)]
        self.assertIsNotNone(judged(LINE_WEEK, rows))
        self.assertIsNone(judged(LINE_WEEK, rows[::-1]))

    def test_a_stale_reading_refuses_its_own_pool(self):
        why = judged(LINE_WEEK, [line_reading(10, 84, age_minutes=25 * 60)])
        self.assertIn("no reading in the last day", why)
        self.assertIn("this pool only", why)

    def test_used_up_is_refused_whatever_the_line(self):
        why = judged(LINE_WEEK, [line_reading(100, 1)])
        self.assertIn("used up", why)

    def test_never_over_line_end(self):
        why = judged(LINE_WEEK, [line_reading(99.5, 0.01)])
        self.assertIn("it opens at its reset", why)


class QuotaLineCoordinatorTest(unittest.TestCase):

    def test_a_turn_is_admitted_within_its_allowance(self):
        self.assertIsNone(
            judged(LINE_WEEK, [line_reading(59, 84)], True))
        self.assertIsNotNone(
            judged(LINE_WEEK, [line_reading(59, 84)]))

    def test_a_turn_over_its_allowance_is_refused(self):
        why = judged(LINE_WEEK, [line_reading(60, 84)], True)
        self.assertIn("plus 10 for a coordinator's turn", why)

    def test_the_allowance_does_not_pass_line_end(self):
        self.assertIsNotNone(
            judged(LINE_WEEK, [line_reading(99.5, 1)], True))


class QuotaLineRaisedAllowanceTest(unittest.TestCase):
    """russ, 2026-11-29, of the coordinators' allowance: "We can raise it
    for just this week": 30 points until the Claude week's reset on
    2026-12-04T08:00Z, then 10 again."""

    def test_the_raise_holds_until_the_reset_and_then_ends(self):
        before = datetime.datetime(2026, 12, 4, 7, 0,
                                   tzinfo=datetime.timezone.utc)
        after = datetime.datetime(2026, 12, 4, 9, 0,
                                  tzinfo=datetime.timezone.utc)
        self.assertEqual(admission.coordinator_allowance(before), 30.0)
        self.assertEqual(admission.coordinator_allowance(after), 10.0)

    def test_a_turn_twenty_five_over_is_admitted_this_week_only(self):
        # 84 of 168 hours left: the line is at 49.5.
        this_week = datetime.datetime(2026, 11, 30, 20, 0,
                                      tzinfo=datetime.timezone.utc)
        rows = [line_reading(74.5, 84, now=this_week)]
        self.assertIsNone(judged(LINE_WEEK, rows, True, this_week))
        why = judged(LINE_WEEK, rows, False, this_week)
        self.assertIn("over its line", why)

        later = datetime.datetime(2026, 12, 8, 0, 0,
                                  tzinfo=datetime.timezone.utc)
        rows = [line_reading(74.5, 84, now=later)]
        why = judged(LINE_WEEK, rows, True, later)
        self.assertIn("plus 10 for a coordinator's turn", why)


class QuotaLineOffsetTest(unittest.TestCase):
    """A pool's `line_offset` in pools.toml moves its line by that many
    points for every job: russ's one number to change by hand."""

    def test_an_offset_raises_the_line_for_a_workers_job(self):
        # 84 of 168 hours left: the line is at 49.5.
        rows = [line_reading(60, 84)]
        self.assertIsNotNone(judged(LINE_WEEK, rows))
        self.assertIsNone(judged(dict(LINE_WEEK, line_offset=11), rows))
        why = judged(dict(LINE_WEEK, line_offset=5), rows)
        self.assertIn("over its line of 49.5% plus 5 by its line_offset",
                      why)
        # 55 of 99 is 55.6% of the week: 93.3 h in, 9.3 h from now.
        self.assertIn("it opens about 2026-12-15T09:20Z", why)

    def test_a_negative_offset_lowers_it(self):
        rows = [line_reading(45, 84)]
        self.assertIsNone(judged(LINE_WEEK, rows))
        self.assertIsNotNone(judged(dict(LINE_WEEK, line_offset=-10), rows))

    def test_an_offset_adds_to_a_turns_allowance(self):
        rows = [line_reading(64, 84)]
        self.assertIsNotNone(judged(LINE_WEEK, rows, True))
        self.assertIsNone(
            judged(dict(LINE_WEEK, line_offset=5), rows, True))

    def test_an_offset_does_not_pass_line_end(self):
        rows = [line_reading(99.5, 1)]
        self.assertIsNotNone(
            judged(dict(LINE_WEEK, line_offset=50), rows))

    def test_an_offset_that_is_no_number_refuses_its_own_pool(self):
        why = judged(dict(LINE_WEEK, line_offset="high"),
                     [line_reading(10, 84)])
        self.assertIn("line_offset that is no number", why)
        self.assertIn("this pool only", why)


class QuotaLineEarlyTest(unittest.TestCase):
    """A pool's `line_early_hours` ends its line that many hours before its
    reset (russ, 2026-12-01: "runs all quota pools out except max2 12h
    before its expiration. That way there's some room for inaccuracy in our
    pacing.")."""

    EARLY = dict(LINE_WEEK, line_early_hours=12)

    def test_the_line_rises_over_the_shortened_window(self):
        # 84 of 168 hours left: 84 of the 156 paced hours are gone, so the
        # line is at 53.3, not 49.5.
        rows = [line_reading(52, 84)]
        self.assertIsNotNone(judged(LINE_WEEK, rows))
        self.assertIsNone(judged(self.EARLY, rows))
        self.assertIn("over its line of 53.3%",
                      judged(self.EARLY, [line_reading(60, 84)]))

    def test_the_line_is_at_its_end_from_then_to_the_reset(self):
        for left in (12, 6, 0.5):
            self.assertIsNone(judged(self.EARLY, [line_reading(99, left)]))
        # 13 hours left: 155 of the 156 paced hours, a line at 98.4.
        self.assertIsNotNone(
            judged(self.EARLY, [line_reading(98.5, 13)]))

    def test_a_refusal_says_when_the_earlier_line_opens(self):
        # 60 of 99 of the 156 paced hours is 94.5 h in, 10.5 h from now.
        why = judged(self.EARLY, [line_reading(60, 84)])
        self.assertIn("it opens about 2026-12-15T10:3", why)

    def test_an_early_end_that_cannot_be_is_refused_on_its_own_pool(self):
        for bad in ("soon", -1, 168, True):
            why = judged(dict(LINE_WEEK, line_early_hours=bad),
                         [line_reading(10, 84)])
            self.assertIn("line_early_hours", why)
            self.assertIn("this pool only", why)

    def test_a_decision_row_names_the_earlier_line(self):
        row = admission.decision_row(
            LINE_NOW, True, None, {}, "owner", [self.EARLY],
            [dict(line_reading(10, 84), pool="Claude week")])
        self.assertAlmostEqual(row["pools"][0]["line"], 99 * 84 / 156)


class QuotaLineShortWindowTest(unittest.TestCase):

    def test_a_session_pool_is_not_paced(self):
        self.assertIsNone(
            judged(LINE_SESSION, [line_reading(97, 4.9)]))

    def test_a_daily_pool_is_not_paced(self):
        self.assertIsNone(
            judged(LINE_DAILY, [line_reading(97, 23)]))

    def test_a_used_up_short_window_is_refused(self):
        self.assertIn("used up", judged(LINE_SESSION, [line_reading(100, 3)]))

    def test_a_used_up_short_window_that_ended_admits(self):
        self.assertIsNone(
            judged(LINE_SESSION, [line_reading(100, -0.1)]))

    def test_a_reading_with_no_reset_is_not_paced(self):
        self.assertIsNone(
            judged(LINE_WEEK, [line_reading(50, None)]))

    def test_a_zero_length_window_is_not_paced(self):
        pool = dict(LINE_WEEK, window_seconds=0)
        self.assertIsNone(
            judged(pool, [line_reading(50, 84)]))


class LineRuleTest(unittest.TestCase):
    """check judges a pool by the quota rule alone (russ, 2026-11-29: "Look to
    achieve the goals with the simplest approach possible."). At NOW the
    week has 48 of its 168 hours left, so its line is at 70.7%."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.pools = os.path.join(tmp.name, "pools.toml")
        self.history = os.path.join(tmp.name, "pools_history.json")
        self.ledger = os.path.join(tmp.name, "reservations.json")
        self.decisions = os.path.join(tmp.name, "decisions.jsonl")
        log = mock.patch.object(admission, "DEFAULT_DECISIONS",
                                self.decisions)
        log.start()
        self.addCleanup(log.stop)
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n\n'
                    '[[pool]]\nname = "Gemini week"\nkind = "weekly"\n\n'
                    '[[pool]]\nname = "Gemini five-hour"\n'
                    'kind = "session"\n')

    def check(self, pool, used, *argv, stale_gemini=False):
        rows = [reading("Claude week", 0, used),
                reading("Gemini week", 30 if stale_gemini else 0, 10.0),
                reading("Gemini five-hour", 0, 97.0)]
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump(rows, f)
        out, err = io.StringIO(), io.StringIO()
        code = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--reservations", self.ledger,
             "--now", "2026-11-04T12:00:00Z", "--pool", pool,
             "--priority", "3", *argv], out, err)
        return code, out.getvalue(), err.getvalue()

    def test_a_job_at_its_line_is_admitted(self):
        code, out, err = self.check("Claude week", 70.0)

        self.assertEqual((code, err), (0, ""))
        self.assertIn("admitted: Claude week", out)

    def test_a_job_over_its_line_is_refused_and_told_what_is_open(self):
        code, _, err = self.check("Claude week", 71.0)

        self.assertEqual(code, 1)
        first, second = err.splitlines()
        self.assertIn("Claude week is at 71.0%, over its line of 70.7%",
                      first)
        self.assertIn("it opens about 2026-11-04T12:", first)
        self.assertEqual(
            second, "admission: pools open to a worker's job now: "
            "Gemini week, Gemini five-hour")

    # F1309: the pools a refusal names as open are those a worker's job
    # could start on: not one whose providers are all marked, and not one
    # with no slot free.

    LATER = "2026-11-05T00:00:00Z"
    EARLIER = "2026-11-04T00:00:00Z"

    def told_open(self, marks, *argv, pools="", readings=()):
        """What a refusal of a job on Claude week says after its reason.

        The check is open_check's, which it expects to refuse.
        """
        code, _, err = self.open_check(
            marks, *argv, pools=pools, readings=readings)
        self.assertEqual(code, 1)
        return err.splitlines()[1:]

    def open_check(self, marks, *argv, pools="", readings=(),
                   pool="Claude week"):
        """A check of a job on `pool`: (exit, stdout, stderr).

        The pools are Claude week, over its line; Plus, a weekly pool of
        the provider openai; Two routes, a weekly pool of agy/claude and
        agy/gpt; Free, which has no meter and is marked as opencode; and
        Local, which has no meter and one slot, of the provider yubaba.
        `marks` is the marks file's text; `pools` is more of the pools
        file's, and `readings` are later readings.
        """
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n\n'
                    '[[pool]]\nname = "Plus"\nkind = "weekly"\n'
                    'providers = ["openai"]\n\n'
                    '[[pool]]\nname = "Two routes"\nkind = "weekly"\n'
                    'routes = ["agy/claude", "agy/gpt"]\n\n'
                    '[[pool]]\nname = "Free"\nkind = "daily"\n'
                    'meter = "availability_mark"\nmark = "opencode"\n\n'
                    '[[pool]]\nname = "Local"\nkind = "session"\n'
                    'meter = "availability_mark"\nmark = "yubaba"\n'
                    'providers = ["yubaba"]\nconcurrency = 1\n' + pools)
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump([reading("Claude week", 0, 71.0),
                       reading("Plus", 1, 10.0),
                       reading("Two routes", 0, 10.0), *readings], f)
        path = os.path.join(os.path.dirname(self.pools), "marks.json")
        with open(path, "w", encoding="utf-8") as f:
            f.write(marks)
        out, err = io.StringIO(), io.StringIO()
        code = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--reservations", self.ledger, "--availability", path,
             "--now", "2026-11-04T12:00:00Z", "--pool", pool,
             "--priority", "3", *argv], out, err)
        return code, out.getvalue(), err.getvalue()

    @staticmethod
    def marked(*keys, until=LATER):
        """A marks file's text: each of `keys` marked until `until`."""
        return json.dumps({"marks": {
            key: {"until": until, "reason": "quota"} for key in keys}})

    OPEN = "admission: pools open to a worker's job now: "
    NO_METER = ("admission: open only because no meter reads it, until a "
                "refusal marks it: %s")

    def test_every_pool_under_its_line_with_no_mark_is_told_open(self):
        self.assertEqual(
            self.told_open(self.marked()),
            [self.OPEN + "Plus, Two routes, Free, Local",
             self.NO_METER % "Free, Local"])

    def test_a_pool_whose_provider_is_marked_is_not_told_open(self):
        self.assertEqual(
            self.told_open(self.marked("openai", "opencode")),
            [self.OPEN + "Two routes, Local", self.NO_METER % "Local"])

    def test_a_mark_that_has_ended_hides_no_pool(self):
        self.assertEqual(
            self.told_open(self.marked("openai", until=self.EARLIER))[0],
            self.OPEN + "Plus, Two routes, Free, Local")

    def test_a_pool_with_one_route_unmarked_is_told_open(self):
        self.assertEqual(
            self.told_open(self.marked("agy/claude"))[0],
            self.OPEN + "Plus, Two routes, Free, Local")

    def test_a_pool_with_every_route_marked_is_not_told_open(self):
        self.assertEqual(
            self.told_open(self.marked("agy"))[0],
            self.OPEN + "Plus, Free, Local")

    def test_a_pool_with_no_slot_free_is_not_told_open(self):
        self.assertEqual(
            self.told_open(self.marked(), "--running", "yubaba/model"),
            [self.OPEN + "Plus, Two routes, Free",
             self.NO_METER % "Free"])

    def test_with_no_meterless_pool_open_nothing_is_said_of_meters(self):
        self.assertEqual(
            self.told_open(self.marked("opencode", "yubaba")),
            [self.OPEN + "Plus, Two routes"])

    # A job on a provider draws every pool of it: a five-hour window that
    # is open is no place to start while the week beside it refuses.
    FIVE_HOUR = ('\n[[pool]]\nname = "Plus five-hour"\nkind = "session"\n'
                 'providers = ["openai"]\n')

    def test_a_pool_is_told_open_with_the_pools_drawn_beside_it(self):
        self.assertEqual(
            self.told_open(self.marked(), pools=self.FIVE_HOUR)[0],
            self.OPEN + "Plus, Two routes, Free, Local, Plus five-hour")

    def test_a_pool_beside_one_that_refuses_is_not_told_open(self):
        self.assertEqual(
            self.told_open(self.marked(), pools=self.FIVE_HOUR,
                           readings=[reading("Plus", 0, 100.0)])[0],
            self.OPEN + "Two routes, Free, Local")

    # What a refusal names as open is advice: a pool it cannot judge (here
    # one whose config_dir is no path) costs the advice and nothing else.
    NO_PATH = ('\n[[pool]]\nname = "Odd"\nkind = "weekly"\n'
               'config_dir = 1\n')

    def test_a_refusal_that_cannot_name_the_open_pools_stays_a_refusal(self):
        code, _, err = self.open_check(self.marked(), pools=self.NO_PATH)

        self.assertEqual(code, 1)
        reason, said = err.splitlines()
        self.assertIn("Claude week is at 71.0%, over its line", reason)
        self.assertIn("admission: the pools open now could not be named (",
                      said)

    def test_an_admitted_job_is_admitted_whatever_the_other_pools_are(self):
        code, out, err = self.open_check(
            self.marked(), pools=self.NO_PATH, pool="Plus")

        self.assertEqual((code, err), (0, ""))
        self.assertIn("admitted: Plus", out)
        self.assertIn("reservation: ", out)

    def test_marks_that_cannot_be_read_are_said_and_no_pool_is_named(self):
        said, = self.told_open("{")

        self.assertIn("admission: cannot read the marks (", said)
        self.assertIn("so the pools open now are not named", said)

    def test_a_turn_is_admitted_within_ten_points_of_its_line(self):
        code, _, err = self.check("Claude week", 80.0, "--turn", "cold")
        self.assertEqual((code, err), (0, ""))

        code, _, err = self.check("Claude week", 81.0, "--turn", "warm")
        self.assertEqual(code, 1)
        self.assertIn("plus 10 for a coordinator's turn", err)

    def test_a_deciding_review_has_the_allowance_of_a_turn(self):
        # russ, 2026-11-29, asked whether review seats should have it:
        # "It's your design. Should we allow it?" A change in flight is
        # worth nothing until it lands, and it lands on a review.
        code, _, err = self.check("Claude week", 80.0, "--deciding")
        self.assertEqual((code, err), (0, ""))

        code, _, err = self.check("Claude week", 81.0, "--deciding")
        self.assertEqual(code, 1)
        self.assertIn("plus 10 for a deciding review", err)
        self.assertEqual(self.logged()[-1]["kind"], "review")

    def test_no_job_is_exempt(self):
        for flags in (("--work-claims",
                       '[{"priority": 0, "expiry": null, "row": "F1"}]'),
                     ("--dispatching-turn", "k")):
            with self.subTest(flags=flags):
                code, _, err = self.check("Claude week", 71.0, *flags)

                self.assertEqual(code, 1, err)
                self.assertIn("over its line", err)

    def logged(self):
        with open(self.decisions, encoding="utf-8") as f:
            return [json.loads(line) for line in f]

    def test_every_decision_is_logged_as_one_line(self):
        self.check("Claude week", 70.0, "--coordinator", "Hopper")
        self.check("Claude week", 81.0, "--turn", "cold",
                   "--coordinator", "Hopper")

        admitted, refused = self.logged()
        self.assertEqual(admitted["at"], "2026-11-04T12:00:00+00:00")
        self.assertEqual(
            (admitted["admitted"], admitted["kind"], admitted["owner"],
             admitted["reason"]), (True, "job", "Hopper", None))
        (pool,) = admitted["pools"]
        self.assertEqual((pool["name"], pool["used_pct"]),
                         ("Claude week", 70.0))
        self.assertAlmostEqual(pool["line"], 70.71, places=2)
        self.assertAlmostEqual(pool["limit"], 70.71, places=2)
        self.assertEqual((refused["admitted"], refused["kind"]),
                         (False, "turn"))
        self.assertIn("Claude week is at 81.0%", refused["reason"])
        self.assertAlmostEqual(refused["pools"][0]["limit"], 80.71,
                               places=2)

    def test_a_log_that_cannot_be_written_refuses_nothing(self):
        with mock.patch.object(admission, "DEFAULT_DECISIONS",
                               os.path.join(self.decisions, "no", "dir")):
            code, _, err = self.check("Claude week", 70.0)

        self.assertEqual((code, err), (0, ""))

    def test_a_short_window_is_not_paced(self):
        code, _, err = self.check("Gemini five-hour", 0.0)

        self.assertEqual((code, err), (0, ""))

    def test_a_stale_meter_refuses_its_own_pool_and_no_other(self):
        code, _, err = self.check("Gemini week", 10.0, stale_gemini=True)
        self.assertEqual(code, 1)
        self.assertIn("Gemini week has no reading in the last day", err)

        code, _, err = self.check("Claude week", 10.0, stale_gemini=True)
        self.assertEqual((code, err), (0, ""))


class ApiCreditTest(unittest.TestCase):
    """An `api/MODEL` job draws the Anthropic API credit, which the Console
    meter reads (F531): the pool is paced like the others, and a ledger that
    may count less than was spent admits nothing."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.pools = os.path.join(tmp.name, "pools.toml")
        self.history = os.path.join(tmp.name, "pools_history.json")
        self.ledger = os.path.join(tmp.name, "ledger.jsonl")
        self.availability = os.path.join(tmp.name, "availability.json")
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Anthropic API credit"\n'
                    'kind = "monthly"\ntarget = 95\nproviders = ["api"]\n')
        self.rows([reading(POOL, 1, 1.0, NEXT_MONTH),
                   reading(POOL, 0, 1.0, NEXT_MONTH)])

    def rows(self, rows):
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump(rows, f)

    def run_main(self, model, *extra, pools=True, ledger=None):
        out, err = io.StringIO(), io.StringIO()
        argv = ["check", "--history", self.history, "--api-ledger",
                ledger or self.ledger, "--cost-bound-points", "0",
                "--availability", self.availability,
                "--now", "2026-11-04T12:00:00Z", "--model", model,
                "--priority", "3", *extra]
        if pools:
            argv += ["--pools", self.pools]
        code = admission.main(argv, out, err)
        return code, out.getvalue(), err.getvalue()

    def poison(self):
        with open(self.ledger + ".poisoned", "w", encoding="utf-8") as f:
            f.write("a reply was lost\n")

    def test_a_poisoned_ledger_refuses_every_api_job(self):
        with open(self.ledger + ".poisoned", "w", encoding="utf-8") as f:
            f.write("a reply was lost\n")

        code, _, err = self.run_main("api/claude-opus-5-5")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("poisoned", err)
        self.assertIn("a reply was lost", err)

    def test_an_api_job_that_matches_no_pool_is_refused(self):
        # A local pools file replaces the seed's pools as a whole, so this
        # one leaves api/ with no pool.
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Other"\nkind = "session"\n'
                    'providers = ["ollama-cloud"]\n')
        code, _, err = self.run_main("api/claude-opus-5-5")
        other = self.run_main("ollama-cloud/kimi-k3")[0]

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("no pool", err)
        self.assertEqual(other, 0)

    def test_a_ledger_path_with_no_home_is_no_answer_for_an_api_job(self):
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("HOME", None)
            code, _, err = self.run_main("api/claude-opus-5-5",
                                         ledger="~/ledger.jsonl")
            other = self.run_main("ollama-cloud/kimi-k3",
                                  ledger="~/ledger.jsonl")[0]
        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("ledger", err)
        self.assertEqual(other, 0)

    def test_the_pool_name_form_checks_the_ledger_of_the_api_pool(self):
        self.poison()

        code, _, err = self.run_main("api/x")
        by_pool = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--api-ledger", self.ledger, "--availability",
             self.availability, "--now", "2026-11-04T12:00:00Z",
             "--pool", POOL, "--priority", "3"], io.StringIO(),
            io.StringIO())

        self.assertEqual((code, by_pool),
                         (admission.NOT_CAPACITY, admission.NOT_CAPACITY))
        self.assertIn("poisoned", err)

    def test_the_pool_name_form_reads_the_providers_in_lower_case(self):
        self.poison()
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Anthropic API credit"\n'
                    'kind = "monthly"\ntarget = 95\nproviders = ["API"]\n')

        by_pool = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--api-ledger", self.ledger, "--availability",
             self.availability, "--now", "2026-11-04T12:00:00Z",
             "--pool", POOL, "--priority", "3"], io.StringIO(),
            io.StringIO())

        self.assertEqual(by_pool, admission.NOT_CAPACITY)

    def test_a_poison_marker_does_not_stop_a_max_job(self):
        self.poison()
        for model in ("max/opus", "claude-opus-5-5", "opus"):
            self.assertEqual(self.run_main(model)[0], 0, model)

    def test_a_poisoned_ledger_does_not_stop_other_models(self):
        with open(self.ledger + ".poisoned", "w", encoding="utf-8") as f:
            f.write("a reply was lost\n")

        self.assertEqual(self.run_main("ollama-cloud/kimi-k3")[0], 0)


class PickViewTest(unittest.TestCase):
    """pick_view: what the model chain's pick weighs of admission for an
    entry now, changing nothing: the pick skips or ranks last an entry
    admission would refuse now."""

    POOLS = [weekly(providers=["claude"]),
             {"name": "Ollama Pro", "kind": "session", "concurrency": 1,
              "providers": ["ollama-cloud"]}]
    HELD = {"version": 1, "breaches": {}, "reservations": {"r1": {
        "owner": "someone", "provider": "claude",
        "created_at": "2026-11-04T11:00:00+00:00",
        "charges": {"Claude week": {"points": 10.0,
                                    "window_end": RESETS}}}}}
    EMPTY = {"version": 1, "breaches": {}, "reservations": {}}

    def view(self, model, used=50, body=None, measurements=None,
             running=()):
        return admission.pick_view(
            model, self.POOLS, [reading("Claude week", 1, used)],
            self.EMPTY if body is None else body, measurements,
            list(running), NOW)

    def test_a_pool_with_room_is_not_refused_and_says_its_window(self):
        view = self.view("max/opus")
        self.assertEqual(view, {"refused": None, "window_end": RESETS,
                                "service": None})

    def test_a_zero_window_ends_now_even_without_a_reset_reading(self):
        pool = {"name": "Local", "kind": "session", "window_seconds": 0,
                "providers": ["yubaba"], "concurrency": 1}
        view = admission.pick_view(
            "yubaba/model", [pool], [], self.EMPTY, None, [], NOW)
        self.assertEqual(view["window_end"], pick_cost.ENDS_NOW)
        self.assertIsNone(view["refused"])

    def test_the_pick_ranks_a_zero_window_before_an_earlier_planned_end(self):
        # model_chain's pick weighs these views and the dashboard plan's
        # facts. The local pool has no facts; admission admits Ollama Pro
        # (a session pool, no ceiling) but has no reading of it, so its
        # end is the plan's, an hour before NOW. The zero window's
        # pick_cost.ENDS_NOW still ranks before that earlier end; the name
        # alone would put ollama-cloud/model first.
        local = {"name": "Local", "kind": "session", "window_seconds": 0,
                 "providers": ["yubaba"], "concurrency": 1}
        views = {model: admission.pick_view(
            model, self.POOLS + [local], [], self.EMPTY, None, [], NOW)
            for model in ("ollama-cloud/model", "yubaba/model")}
        self.assertEqual(views["ollama-cloud/model"],
                         {"refused": None, "window_end": None,
                          "service": None})
        planned = {"pool": "Ollama Pro", "window_end": (
            NOW - datetime.timedelta(hours=1)).strftime("%Y-%m-%dT%H:%M:%SZ")}
        # The test calls pick_cost.choose on the views pick_view gives, as
        # model_chain does for a chain with tiers.
        choice = pick_cost.choose([
            pick_cost.Candidate("ollama-cloud/model", 0, planned,
                                views["ollama-cloud/model"]),
            pick_cost.Candidate("yubaba/model", 0, None,
                                views["yubaba/model"])], 1.0)
        self.assertEqual(choice.entry, "yubaba/model")

    def test_a_pool_at_its_concurrency_limit_refuses(self):
        view = self.view("ollama-cloud/kimi", running=["ollama-cloud"])
        self.assertIn("concurrency limit", view["refused"])
        self.assertIsNone(view["window_end"])

    def test_a_model_on_no_pool_has_nothing_to_say(self):
        self.assertEqual(self.view("free-host/model"), {
            "refused": None, "window_end": None, "service": None})

    def test_the_view_changes_no_ledger(self):
        body = json.loads(json.dumps(self.HELD))
        self.view("max/opus", body=body)
        self.assertEqual(body, self.HELD)

    # F966 meets F965 (Hamming's seat f966j): the pick must judge the
    # windows check judges, or it ranks last every entry check admits.

    def test_a_window_its_meter_stopped_reporting_is_not_weighed(self):
        pools = [weekly("Gone week", providers=["claude"], meter="m"),
                 weekly(providers=["claude"], meter="m")]
        gone = (NOW - datetime.timedelta(days=7)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        view = admission.pick_view(
            "max/opus", pools,
            [reading("Gone week", 14 * 24, 30, resets=gone),
             reading("Claude week", 1, 50)], self.EMPTY, None, [], NOW)
        self.assertEqual((view["refused"], view["window_end"]),
                         (None, RESETS))

    def new_window(self, hours_ago, reset_hours_ago):
        reset = NOW - datetime.timedelta(hours=reset_hours_ago)
        return admission.pick_view(
            "max/opus", self.POOLS,
            [reading("Claude week", hours_ago, 80, resets=reset.strftime(
                "%Y-%m-%dT%H:%M:%SZ"))], self.EMPTY, None, [], NOW), reset

    def test_a_window_reset_less_than_a_window_ago_is_not_refused(self):
        view, reset = self.new_window(30, 24)
        self.assertIsNone(view["refused"])


class MarkTest(unittest.TestCase):
    """A model whose provider the model_chain marks exhausted is refused,
    named or picked (Main's rule for F430, 2026-11-05)."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.pools = os.path.join(tmp.name, "pools.toml")
        self.history = os.path.join(tmp.name, "pools_history.json")
        self.marks = os.path.join(tmp.name, "model_availability.json")
        # These cases judge marks alone: no pools, not the seed's.
        seed = os.path.join(tmp.name, "seed.toml")
        with open(seed, "w", encoding="utf-8") as f:
            f.write("")
        patch = mock.patch.object(admission.model_chain, "config_seed",
                                  return_value=seed)
        patch.start()
        self.addCleanup(patch.stop)
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write("")
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump([], f)

    def write_marks(self, marks):
        with open(self.marks, "w", encoding="utf-8") as f:
            json.dump({"marks": marks}, f)

    def run_main(self, model, *argv):
        out, err = io.StringIO(), io.StringIO()
        code = admission.main(
            ["check", "--pools", self.pools, "--history", self.history,
             "--availability", self.marks, "--now", "2026-11-04T12:00:00Z",
             "--model", model, "--priority", "3", *argv], out, err)
        return code, err.getvalue()

    def test_a_named_model_of_an_exhausted_provider_is_refused(self):
        self.write_marks({"ollama-cloud": {
            "until": "2026-11-04T18:00:00Z", "reason": "weekly cap"}})

        code, err = self.run_main("ollama-cloud/glm-5")

        self.assertEqual(code, 1)
        self.assertIn("ollama-cloud", err)
        self.assertIn("weekly cap", err)

    def test_a_mark_on_the_model_or_its_variant_refuses_too(self):
        self.write_marks({"ollama-cloud/glm-5": {
            "until": None, "reason": "gone"}})

        self.assertEqual(self.run_main("ollama-cloud/glm-5#high")[0], 1)
        self.assertEqual(self.run_main("ollama-cloud/other")[0], 0)

    def test_an_expired_mark_or_no_marks_file_admits(self):
        self.write_marks({"ollama-cloud": {
            "until": "2026-11-04T11:00:00Z", "reason": "old"}})
        self.assertEqual(self.run_main("ollama-cloud/glm-5")[0], 0)

        os.unlink(self.marks)
        self.assertEqual(self.run_main("ollama-cloud/glm-5")[0], 0)

    def test_the_non_deciding_mark_spares_a_deciding_review(self):
        self.write_marks({"ollama-cloud@non-deciding": {
            "until": None, "reason": "reserved"}})

        self.assertEqual(self.run_main("ollama-cloud/glm-5")[0], 1)
        self.assertEqual(
            self.run_main("ollama-cloud/glm-5", "--deciding")[0], 0)

    def test_an_unreadable_marks_file_is_no_answer_and_refuses(self):
        with open(self.marks, "w", encoding="utf-8") as f:
            f.write("not json")

        code, err = self.run_main("ollama-cloud/glm-5")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("no answer", err)


def outage_of(row, tools):
    """`row` when it is an open OUTAGE row of main (admission.outage_rows),
    else None."""
    rows = admission.outage_rows(tools) or []
    return row if row in [name for name, _ in rows] else None


def row_is_open_outage(row, tools):
    return outage_of(row, tools) is not None


class OutageMainTest(unittest.TestCase):
    """F1107/F1109 (Main, 2026-11-19): admission reads an outage's row from
    main's tip, not from the checkout whose admission.py runs, so a job
    launched with a lane's older tools still honours an outage opened on
    main since: `git -C <main> show main:docs/plan/followups/ROW.tsv`, <main>
    being the checkout above lanes/ for a lane's tools and the checkout
    itself for main's own (the production path: the drainer runs
    <main>/tools/agents/admission.py)."""

    ROWS = (("F1500", "open"), ("F1501", "done: abc"))
    OPEN_ROW = {
        "id": "F1500", "date": "2026-11-19", "owner": "Erlang",
        "trigger": "OUTAGE: an outage", "what": "an outage",
        "status": "open",
    }

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        self.main, self.tools = outage_fixture.main_repo(self.root, self.ROWS)

    def test_a_row_only_main_has_is_honoured_from_a_lane_without_it(self):
        self.assertFalse(os.path.exists(os.path.join(
            self.main, "lanes", "lane-1", "docs")))
        self.assertEqual(outage_of("F1500", self.tools), "F1500")

    def test_the_tools_of_main_itself_read_main(self):
        _, tools = outage_fixture.main_repo(
            os.path.join(self.root, "again"), self.ROWS, ())
        self.assertEqual(outage_of("F1500", tools), "F1500")
        self.assertIsNone(outage_of("F1501", tools))

    def test_a_closed_or_missing_row_on_main_exempts_nothing(self):
        self.assertIsNone(outage_of("F1501", self.tools))
        self.assertIsNone(outage_of("F1502", self.tools))

    def test_the_lanes_own_file_is_no_fallback(self):
        lane_rows = os.path.join(self.main, "lanes", "lane-1", "docs", "plan",
                                 "followups")
        os.makedirs(lane_rows)
        with open(os.path.join(lane_rows, "F1502.tsv"), "w",
                  encoding="utf-8") as f:
            f.write("\t".join(["F1502", "d", "o", "-", "w", "open"]) + "\n")
        self.assertIsNone(outage_of("F1502", self.tools))

    def test_a_directory_that_is_no_git_repository_is_no_exemption(self):
        # Bazel's runfiles hold the tools outside any checkout.
        tools = os.path.join(self.root, "runfiles", "tools", "agents")
        os.makedirs(tools)
        self.assertIsNone(outage_of("F1500", tools))

    def test_a_lane_whose_main_is_no_git_repository_is_no_exemption(self):
        tools = os.path.join(self.root, "plain", "lanes", "lane-1", "tools",
                             "agents")
        os.makedirs(tools)
        self.assertIsNone(outage_of("F1500", tools))

    def test_tools_in_a_plain_directory_below_a_repository_read_none(self):
        # The enclosing repository (here root/main, with F1500 open on its
        # branch main) is not the tools' main: git must not search above
        # the checkout the tools belong to (a plain directory such as
        # Bazel's runfiles, below a repository such as a home directory
        # of dotfiles).
        tools = os.path.join(self.main, "plain", "tools", "agents")
        os.makedirs(tools)
        self.assertIsNone(outage_of("F1500", tools))

    def test_the_callers_git_environment_does_not_pick_the_repository(self):
        other, _ = outage_fixture.main_repo(
            os.path.join(self.root, "other"), (("F1500", "done: abc"),))
        with mock.patch.dict(os.environ, {
                "GIT_DIR": os.path.join(other, ".git"),
                "GIT_WORK_TREE": other,
                "GIT_INDEX_FILE": os.path.join(other, ".git", "index")}):
            self.assertEqual(outage_of("F1500", self.tools), "F1500")

    def test_no_repository_selecting_git_variable_picks_the_repository(self):
        # Every variable `git rev-parse --local-env-vars` lists, and
        # GIT_NAMESPACE (refs/heads/main is read under it), is dropped.
        other, _ = outage_fixture.main_repo(
            os.path.join(self.root, "other"), (("F1500", "done: abc"),))
        for name, value in (
                ("GIT_COMMON_DIR", os.path.join(other, ".git")),
                ("GIT_OBJECT_DIRECTORY",
                 os.path.join(other, ".git", "objects")),
                ("GIT_NAMESPACE", "elsewhere")):
            with self.subTest(name=name), mock.patch.dict(
                    os.environ, {name: value}):
                self.assertEqual(outage_of("F1500", self.tools), "F1500")

    def test_a_tag_named_main_does_not_win_over_the_branch(self):
        outage_fixture.git(self.main, "tag", "main")
        outage_fixture.git(self.main, "rm", "-q", os.path.join(
            "docs", "plan", "followups", "F1500.tsv"))
        outage_fixture.git(self.main, "commit", "-q", "-m", "row gone")
        self.assertIsNone(outage_of("F1500", self.tools))

    def test_a_failing_git_is_no_exemption(self):
        with open(os.path.join(self.main, ".git", "HEAD"), "w",
                  encoding="utf-8") as f:
            f.write("garbage\n")
        self.assertIsNone(outage_of("F1500", self.tools))

    def rewrite_row(self, row, line):
        # Replace row's file in main's working tree and commit it.
        outage_fixture.write_row(self.main, row, line)
        outage_fixture.git(self.main, "add", "docs")
        outage_fixture.git(self.main, "commit", "-q", "-m", "row " + row)

    def test_main_checkout_env_names_main_and_a_repository_of_its_own(self):
        main, env = admission.main_checkout_env(self.tools)
        self.assertEqual(main, os.path.realpath(self.main))
        self.assertEqual(env["GIT_CEILING_DIRECTORIES"], os.path.dirname(main))
        for name in admission.REPOSITORY_GIT_VARIABLES:
            self.assertNotIn(name, env)
        with mock.patch.dict(os.environ, {
                "GIT_DIR": os.path.join(self.main, ".git"),
                "GIT_WORK_TREE": self.main,
                "GIT_NAMESPACE": "elsewhere"}):
            main, env = admission.main_checkout_env(self.tools)
            self.assertEqual(main, os.path.realpath(self.main))
            for name in ("GIT_DIR", "GIT_WORK_TREE", "GIT_NAMESPACE"):
                self.assertNotIn(name, env)
        _, tools = outage_fixture.main_repo(
            os.path.join(self.root, "own"), self.ROWS, ())
        main, _ = admission.main_checkout_env(tools)
        self.assertEqual(main, os.path.realpath(
            os.path.join(self.root, "own", "main")))

    def test_row_is_open_outage_accepts_an_open_outage(self):
        self.assertTrue(row_is_open_outage("F1500", self.tools))

    def test_a_row_line_with_more_than_six_columns_is_not_a_row(self):
        # A closed OUTAGE row with a stray tab in its what field has seven
        # columns. Truncating to six could read the empty sixth as open.
        self.rewrite_row("F1501",
                         "F1501\t2026-11-19\tErlang\tOUTAGE: an "
                         "outage\tan outage\t\tdone: abc")
        self.assertFalse(row_is_open_outage("F1501", self.tools))
        self.assertEqual(admission.outage_rows(self.tools),
                         [("F1500", self.OPEN_ROW)])

    def test_row_is_open_outage_rejects_closed_missing_and_non_outage_rows(
            self):
        self.assertFalse(row_is_open_outage("F1501", self.tools))
        self.assertFalse(row_is_open_outage("F1502", self.tools))
        _, tools = outage_fixture.main_repo(
            os.path.join(self.root, "t"), (("F1504", "open"),),
            triggers={"F1504": "merged: abc"})
        self.assertFalse(row_is_open_outage("F1504", tools))

    def test_outage_rows_are_the_open_outages_of_main(self):
        self.assertEqual(admission.outage_rows(self.tools),
                         [("F1500", self.OPEN_ROW)])

    def test_coloured_git_grep_output_does_not_hide_open_outages(self):
        # color.grep=always wraps each match in ANSI escapes, even when
        # git's output is a pipe. The row read must see the row's text, so
        # the escapes never reach the OUTAGE and line-number checks.
        outage_fixture.git(self.main, "config", "color.grep", "always")
        self.assertEqual(admission.outage_rows(self.tools),
                         [("F1500", self.OPEN_ROW)])

    def test_only_the_first_line_of_a_row_can_make_it_an_open_outage(self):
        # The first line is the row. An OUTAGE-looking later line cannot
        # reopen the closed row that the first line records.
        self.rewrite_row(
            "F1500",
            "F1500\t2026-11-19\tErlang\tOUTAGE: an outage\tan outage\t"
            "done: abc\n"
            "F1500\t2026-11-19\tErlang\tOUTAGE: an outage\tan outage\topen")
        self.assertFalse(row_is_open_outage("F1500", self.tools))
        self.assertEqual(admission.outage_rows(self.tools), [])

    def test_outage_rows_are_in_number_order(self):
        _, tools = outage_fixture.main_repo(
            os.path.join(self.root, "order"), (("F2", "open"), ("F10", "open")))
        self.assertEqual([row for row, _ in admission.outage_rows(tools)],
                         ["F2", "F10"])

    def test_a_row_that_is_not_utf8_is_skipped_not_fatal(self):
        self.rewrite_row("F1501",
                         b"F1501\t2026-11-19\tErlang\tOUTAGE: an "
                         b"outage\t\xff\xfe\topen")
        self.assertEqual(admission.outage_rows(self.tools),
                         [("F1500", self.OPEN_ROW)])

    def test_a_nul_past_git_binary_check_prefix_is_no_open_row(self):
        # git grep -I looks only at the start of a file for a NUL, so a NUL
        # on line 1 past that prefix stays in the grep's output. The line is
        # the whole text after the line number, NUL included, so a closed
        # seven-column row whose NUL follows "open" is not cut to a
        # six-column open one.
        self.rewrite_row("F1501",
                         b"F1501\t2026-11-19\tErlang\tOUTAGE: an outage\t"
                         + b"a" * 9000 + b"\topen\0\tdone: abc")
        self.assertEqual(admission.outage_rows(self.tools),
                         [("F1500", self.OPEN_ROW)])

    def test_a_row_line_that_is_not_six_columns_is_skipped(self):
        self.rewrite_row("F1501",
                         "F1501\t2026-11-19\tErlang\tOUTAGE: broken")
        self.assertEqual(admission.outage_rows(self.tools),
                         [("F1500", self.OPEN_ROW)])

    def test_a_row_file_whose_first_line_names_another_id_is_no_row(self):
        # The grep record's path names the row, and the first line must be
        # that row's own: a file F1500.tsv carrying F1499's line is a
        # displaced row, an open outage of neither id.
        self.rewrite_row("F1500",
                         "F1499\t2026-11-19\tErlang\tOUTAGE: an outage\t"
                         "an outage\topen")
        self.assertEqual(admission.outage_rows(self.tools), [])

    def test_outage_rows_of_a_directory_that_is_no_repository_are_none(self):
        tools = os.path.join(self.root, "runfiles", "tools", "agents")
        os.makedirs(tools)
        self.assertIsNone(admission.outage_rows(tools))

    def test_outage_rows_of_a_repository_with_no_outage_rows_are_empty(self):
        _, tools = outage_fixture.main_repo(
            os.path.join(self.root, "done"), (("F1505", "done: abc"),))
        self.assertEqual(admission.outage_rows(tools), [])


class OutageTest(unittest.TestCase):
    """A work claim keeps the row and the scope of the outage it names
    (F998); it exempts no job from any check."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = tmp.name
        _, self.tools = outage_fixture.main_repo(
            os.path.join(self.root, "r"),
            (("F995", "open"), ("F996", "done: abc123")))

    def claim(self, row, **extra):
        return dict({"owner": "outage:" + row, "priority": 1,
                     "outage": row}, **extra)

    def test_a_claim_on_an_open_row_that_is_no_outage_exempts_nothing(self):
        # A row that stopped being an outage stays open as ordinary work: a
        # claim still naming it must not pass the pace line.
        _, tools = outage_fixture.main_repo(
            os.path.join(self.root, "n1"),
            (("F1029", "open"), ("F995", "open"), ("F996", "done: abc123")),
            triggers={"F1029": "a trigger"})
        self.assertIsNone(outage_of("F1029", tools))
        self.assertEqual(outage_of("F995", tools), "F995")
        self.assertIsNone(outage_of("F996", tools))

    def test_a_claim_keeps_its_outage_row(self):
        kept = admission.admission_policy.claims(
            [self.claim("F995"), self.claim("not-a-row")])
        self.assertEqual(kept[0]["outage"], "F995")
        self.assertNotIn("outage", kept[1])

    def test_a_claim_keeps_a_known_scope_and_drops_an_unknown_one(self):
        kept = admission.admission_policy.claims(
            [self.claim("F995", scope="coordinator"),
             self.claim("F995", scope="row"), self.claim("F995"),
             self.claim("F995", scope="lane"),
             self.claim("F995", scope=3)])
        self.assertEqual([c.get("scope") for c in kept],
                         ["coordinator", "row", None, None, None])
        self.assertEqual([c.get("outage") for c in kept],
                         ["F995", "F995", "F995", None, None])

    def test_concurrency_still_refuses_an_outage(self):
        pool = weekly(concurrency=1, providers=["claude"])
        decision = admission.admit(
            pool, [reading(pool["name"], 0, 10)],
            {"priority": 3, "cost_bound_points": 1, "outage": "F995"},
            ["claude"], NOW)
        self.assertFalse(decision.admitted)


class ClaimRankTest(unittest.TestCase):

    def test_expired_and_impossible_claims_do_not_donate_priority(self):
        for expiry, remaining in ((NOW.isoformat(), 0), (RESETS, 1e300)):
            job = {"class": 3, "work_claims": [{"owner": "worker",
                   "priority": 1, "expires_at": expiry,
                   "remaining_service_seconds": remaining}]}
            self.assertEqual(admission.admission_policy.inherited(job, NOW),
                             (3, None, []))


class AccountPoolsTest(unittest.TestCase):
    """A pool that names a config_dir is one Claude login's, and a job is
    judged by the pools of the login it runs under and no other's (russ,
    2026-12-01, of spending from his second account: "Yes, proceed as
    planned."). At NOW the week's line is at 70.7%."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.pools = os.path.join(tmp.name, "pools.toml")
        self.history = os.path.join(tmp.name, "pools_history.json")
        self.ledger = os.path.join(tmp.name, "reservations.json")
        log = mock.patch.object(admission, "DEFAULT_DECISIONS",
                                os.path.join(tmp.name, "decisions.jsonl"))
        log.start()
        self.addCleanup(log.stop)
        with open(self.pools, "w", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "Claude week"\nkind = "weekly"\n'
                    'providers = ["claude"]\nconfig_dir = "~/.claude"\n\n'
                    '[[pool]]\nname = "Claude week 2"\nkind = "weekly"\n'
                    'providers = ["claude"]\n'
                    'config_dir = "~/.claude-2"\n\n'
                    '[[pool]]\nname = "Gemini week"\nkind = "weekly"\n'
                    'providers = ["agy"]\n')
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump([reading("Claude week", 0, 90.0),
                       reading("Claude week 2", 0, 5.0),
                       reading("Gemini week", 0, 10.0)], f)

    def check(self, model, config_dir, *argv):
        environ = {"HOME": "/home/u"}
        if config_dir is not None:
            environ["CLAUDE_CONFIG_DIR"] = config_dir
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.dict(os.environ, environ, clear=True):
            code = admission.main(
                ["check", "--pools", self.pools, "--history", self.history,
                 "--reservations", self.ledger,
                 "--now", "2026-11-04T12:00:00Z", "--model", model,
                 "--priority", "3", *argv], out, err)
        return code, err.getvalue()

    def test_the_first_login_is_judged_by_its_own_week(self):
        code, err = self.check("max/claude-opus-5-5", None)

        self.assertEqual(code, 1)
        self.assertIn("Claude week is at 90.0%", err)

    def test_the_second_login_is_judged_by_its_own_week(self):
        code, err = self.check("max/claude-opus-5-5", "/home/u/.claude-2")

        self.assertEqual((code, err), (0, ""))

    def test_a_named_account_overrides_the_environment(self):
        code, err = self.check("max/claude-opus-5-5", "/home/u/.claude-2",
                               "--account", "/home/u/.claude")

        self.assertEqual(code, 1)
        self.assertIn("Claude week is at 90.0%", err)

    def test_a_login_no_pool_names_is_no_answer(self):
        code, err = self.check("max/claude-opus-5-5", "/home/u/.claude-3")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("no pool of the login /home/u/.claude-3", err)

    def test_a_pool_of_no_login_is_judged_under_every_login(self):
        code, err = self.check("agy/gemini-4-argon-medium",
                               "/home/u/.claude-2")

        self.assertEqual((code, err), (0, ""))

    def test_a_waiting_job_keeps_the_login_it_joined_under(self):
        """The set stores the job's arguments, and another process, under
        another login, judges them later."""
        stored = admission.with_account(
            ["check", "--model", "max/claude-opus-5-5", "--priority", "3"],
            {"HOME": "/home/u", "CLAUDE_CONFIG_DIR": "/home/u/.claude-2"})

        self.assertEqual(stored[-2:], ["--account", "/home/u/.claude-2"])
        self.assertEqual(admission.with_account(stored, {"HOME": "/home/u"}),
                         stored)

    def test_a_deferred_launch_keeps_its_login(self):
        self.assertIn("CLAUDE_CONFIG_DIR", admission_reservations.LAUNCH_ENV)


class BurstWalkTest(unittest.TestCase):
    """A walk's work for an entry does not grow with what entries share.

    They share the history, the process root and the ledger's breach
    records (F1305). The verdicts count events, never time.
    """

    setUp = WaitingSetTest.setUp
    save_history = WaitingSetTest.save_history
    argv = WaitingSetTest.argv
    cli = WaitingSetTest.cli
    command = WaitingSetTest.command
    publish = WaitingSetTest.publish
    holder_stat = WaitingSetTest.holder_stat
    READINGS = 40

    def seed(self, entries):
        """Publish `entries` stored checks and what they are judged on.

        That is a breach record and a history of READINGS readings of
        the pool, each with its own times.
        """
        self.proc = self.root / "proc"
        self.proc.mkdir(exist_ok=True)
        self.holder_stat(os.getppid())
        self.ledger = admission_reservations.Ledger({
            "version": 1, "reservations": {}, "breaches": {
                "old": {"provider": "test", "reservation": "gone",
                        "pool": "one", "owner": "owner",
                        "created_at": NOW.isoformat(),
                        "when": NOW.isoformat(), "age_seconds": 1.0}}})
        self.keys = ["burst-%d" % number for number in range(entries)]
        for key in self.keys:
            self.ledger.join(key, "owner", "launch", ["one"],
                             self.argv(key), NOW)
        self.publish()
        ends = NOW + datetime.timedelta(days=3)
        self.history = [
            reading("one", hours, 0, resets=(
                ends + datetime.timedelta(minutes=hours)).strftime(
                    "%Y-%m-%dT%H:%M:%SZ"))
            for hours in range(self.READINGS, 0, -1)]
        self.save_history()

    def decide(self):
        """One `decide` of the published set: (status, stdout)."""
        status, out, err = self.command(
            "decide", "--event", "reading",
            "--running-from-proc", str(self.proc))
        self.assertEqual(status, 0, err)
        return status, out

    def walk_counts(self, entries):
        """Count the events of one `decide` over `entries` stored checks.

        The walk reserves each of them. history: reads of the history
        file. proc: listings of the process root. times: parses of the
        `when` or `resets` of a reading older than the newest, which
        judges. copies: ledger bodies deep-copied. breaches: breach
        records in those copies.
        """
        self.seed(entries)
        old = {row[field] for row in self.history[:-1]
               for field in ("when", "resets")}
        counts = dict.fromkeys(
            ("history", "proc", "times", "copies", "breaches"), 0)
        read_json, listdir = admission.read_json, os.listdir
        parse_time, deepcopy = admission.parse_time, copy.deepcopy

        def counted_read(path, what):
            counts["history"] += what == "history"
            return read_json(path, what)

        def counted_listdir(path):
            counts["proc"] += str(path) == str(self.proc)
            return listdir(path)

        def counted_parse(text):
            counts["times"] += text in old
            return parse_time(text)

        def counted_copy(value, *rest):
            if isinstance(value, dict) and "reservations" in value:
                counts["copies"] += 1
                counts["breaches"] += len(value.get("breaches", ()))
            return deepcopy(value, *rest)

        with mock.patch.object(admission, "read_json", counted_read), \
                mock.patch.object(os, "listdir", counted_listdir), \
                mock.patch.object(admission, "parse_time", counted_parse), \
                mock.patch.object(copy, "deepcopy", counted_copy):
            _, out = self.decide()
        # The walk judged every entry to its end: each was reserved, on
        # a probe of the ledger, with the processes listed.
        self.assertEqual(out.split(),
                         [word for key in self.keys
                          for word in ("reserved:", key)])
        self.assertGreaterEqual(counts["copies"], entries)
        self.assertGreaterEqual(counts["proc"], 1)
        self.assertGreater(counts["times"], 0)
        return counts

    def test_a_walk_reads_the_history_file_once(self):
        self.assertEqual(self.walk_counts(6)["history"], 1)

    def test_a_walk_lists_the_processes_no_more_for_more_entries(self):
        self.assertEqual(self.walk_counts(6)["proc"],
                         self.walk_counts(2)["proc"])

    def test_a_walk_parses_the_history_no_more_for_more_entries(self):
        self.assertEqual(self.walk_counts(6)["times"],
                         self.walk_counts(2)["times"])

    def test_a_walk_copies_no_breach_record(self):
        self.assertEqual(self.walk_counts(6)["breaches"], 0)

    def decided(self):
        """Decide a set of five entries on a pool with two slots.

        Returns what `decide` prints and the ledger it leaves.
        """
        self.seed(5)
        (self.root / "pools.toml").write_text(
            '[[pool]]\nname = "one"\nkind = "weekly"\n'
            'providers = ["test"]\nconcurrency = 2\n', encoding="utf-8")
        _, out = self.decide()
        with open(self.root / "ledger.json", encoding="utf-8") as stream:
            return out, json.load(stream)

    def test_sharing_changes_no_decision(self):
        """A walk that shares decides as one that shares nothing.

        The other reads everything again for each entry and probes a
        whole copy of the ledger.
        """
        shared = self.decided()
        self.assertEqual(shared[0].split(),
                         ["reserved:", "burst-0", "reserved:", "burst-1"])
        self.assertEqual(sorted(shared[1]["waiting"]),
                         ["burst-2", "burst-3", "burst-4"])
        context = admission._waiting_context

        def unshared(*args, seen=None, **named):
            del seen
            return context(*args, **named)

        def whole(ledger):
            return admission_reservations.Ledger(
                copy.deepcopy(ledger.body))

        with mock.patch.object(admission, "_waiting_context", unshared), \
                mock.patch.object(admission, "_probe", whole):
            self.assertEqual(self.decided(), shared)

    def test_unreadable_readings_are_unreadable_for_each_entry(self):
        """A pool's readings that cannot be read are not kept as read."""
        history = admission.WalkHistory(
            [dict(reading("one", 1, 0), when="never")])
        for _ in range(2):
            with self.assertRaises(ValueError):
                admission.line_reading(history, "one", NOW)
        self.assertEqual(history.parsed, {})
        self.seed(2)
        self.history[-1]["when"] = "never"
        self.save_history()
        _, out = self.decide()
        self.assertEqual(out, "")


if __name__ == "__main__":
    unittest.main()
