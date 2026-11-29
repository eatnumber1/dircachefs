# SPDX-License-Identifier: MIT
"""Tests for admission: whether a foreman job may start now, from a pool's
ceiling, its concurrency limit and the jobs already running."""

import copy
import datetime
import io
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import tomllib
import typing
import unittest
from unittest import mock

import admission
import admission_reservations
import foreman
import foreman_session
import model_chain
import outage_fixture
import pick_cost

NOW = datetime.datetime(2026, 11, 4, 12, 0, 0, tzinfo=datetime.timezone.utc)
SESSION_POOL = ('[[pool]]\nname = "one"\nkind = "session"\n'
                'window_seconds = 0\n')
RESETS = "2026-11-06T12:00:00Z"  # 48 hours after NOW.
# F1152 (russ, 2026-11-20: "Spend promotional deliberately"): the
# promotional API credit, granted 2026-11-07 and expiring 2026-12-10, read
# at 70.0% on 2026-11-13 and 70.2% from that evening (the one deciding
# review, $0.4066) until 2026-11-20T11:50:48Z. The local target is 99. A
# point is $2.00 of the $200 grant.
CREDIT = "Anthropic API credit"
CREDIT_NOW = datetime.datetime(2026, 11, 20, 11, 50, 48,
                               tzinfo=datetime.timezone.utc)
CREDIT_EXPIRY = "2026-12-10T00:00:00Z"


def setUpModule():
    """An empty foreman runs directory, so that no test reads the real
    ~/.cache/dcfs/foreman-runs, and an isolated ledger.

    CLI fixtures supply a zero whole-job cost for their fake jobs; real
    nonzero charges and missing-envelope refusal have a dedicated suite
    (admission_reservations_test.py).
    """
    global RUNS, PACING_OFF
    RUNS = tempfile.TemporaryDirectory()
    patcher = mock.patch.object(admission, "DEFAULT_RUNS", RUNS.name)
    patcher.start()
    unittest.addModuleCleanup(patcher.stop)
    ledger = mock.patch.object(admission, "DEFAULT_RESERVATIONS",
                               os.path.join(RUNS.name, "reservations.json"))
    ledger.start()
    unittest.addModuleCleanup(ledger.stop)
    # F971 disabled pacing in the tracked settings, and russ turned the
    # tracked setting back on 2026-11-16 ("Do it. Re-enable pacing");
    # these cases write their own settings with pacing on;
    # PacingSwitchTest reads the tracked file.
    settings = os.path.join(RUNS.name, "admission.toml")
    with open(settings, "w", encoding="utf-8") as f:
        f.write("pace_week_pools = true\n")
    paced = mock.patch.object(admission, "SETTINGS", settings)
    paced.start()
    unittest.addModuleCleanup(paced.stop)
    # Settings with pacing off, as F971 shipped them; russ turned the
    # tracked setting back on 2026-11-16 ("Do it. Re-enable pacing").
    PACING_OFF = os.path.join(RUNS.name, "admission-off.toml")
    with open(PACING_OFF, "w", encoding="utf-8") as f:
        f.write("pace_week_pools = false\n")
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
        """formal/admission_waiting_set.tla:PriorityOrder."""
        self.join("old", **{"class": 3})
        self.join("better", **{"class": 1})
        self.assertEqual(self.walk()[0], ["better", "old"])

    def test_predicate_no_answer_is_local_and_holds_no_pool(self):
        """A no-answer entry walks last and holds no pool.

        Of class 1, it is still walked after every answered entry, and
        the work behind it on its pool is served (russ, 2026-11-21).
        """
        self.join("broken", bound=-1, **{"class": 1})
        self.join("better", **{"class": 2})
        self.join("same")
        self.join("other", pools=("two",))
        reserved, reasons = self.walk()
        self.assertEqual(reserved, ["better", "same", "other"])
        self.assertIn("invalid whole-job cost envelope", reasons["broken"])

    def test_an_entry_with_no_answer_walks_after_every_rank(self):
        """An entry with no answer walks after every answered entry.

        A rank is not only a class of 1 to 3: --priority and work claims
        take any positive number. An answered entry of rank 4 still walks
        before an entry with no answer on its pool, and is served.
        """
        self.join("broken", bound=-1)
        self.join("four", priority=4, **{"class": 4})
        walked = []
        reserved, reasons = admission.decide(
            self.ledger, self.judge, NOW, walked=walked)
        self.assertEqual((walked, reserved), (["four", "broken"], ["four"]))
        self.assertIn("no answer", reasons["broken"])

    def test_an_entry_with_no_answer_leaves_the_ledger_unchanged(self):
        """An entry with no answer reserves nothing and changes nothing.

        The model has no such entry; decide walks it last, holding no
        pool, without writing to the ledger.
        """
        self.join("broken", bound=-1)
        before = copy.deepcopy(self.ledger.body)
        reserved, reasons = self.walk()
        self.assertEqual(reserved, [])
        self.assertIn("ValueError", reasons["broken"])
        self.assertEqual(self.ledger.body, before)

    def test_join_predicate_no_answer_persists_nothing(self):
        """formal/admission_waiting_set.tla:Request requires an answer."""
        self.publish()
        before = (self.root / "ledger.json").read_bytes()
        status, out, err = self.cli(self.argv("bad", bound=-1, extra=(
            "--join-set", "--now", NOW.isoformat())))
        self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
        self.assertIn("invalid whole-job cost envelope", err)
        self.assertEqual((self.root / "ledger.json").read_bytes(), before)

    def test_route_only_waiting_screens_reserve_one_slot(self):
        """formal/admission_waiting_set.tla:Slot/WalkStep count pool names."""
        self.pools[0] = weekly("one", routes=["agy/gemini"], chained=False)
        self.join("first")
        self.join("second")
        reserved, reasons = self.walk()
        self.assertEqual(reserved, ["first"])
        self.assertIn("one screen at a time", reasons["second"])

    def test_providerless_pool_reservations_count_slots(self):
        """formal/admission_waiting_set.tla:FreeSlot counts pool names."""
        self.pools[0] = {"name": "one", "kind": "session",
                         "window_seconds": 0, "concurrency": 1,
                         "chained": True}
        self.join("first")
        self.join("second")
        self.assertEqual(self.walk()[0], ["first"])

    def test_waiting_arguments_drop_transient_pid_and_escape_id(self):
        """formal/admission_waiting_set.tla:Request stores replayable work."""
        argv = admission._waiting_argv(self.argv("old", extra=(
            "--exclude-pid", "123", "--exclude-pid=456")), "-key")
        args = admission._parser().parse_args(argv)
        self.assertEqual(args.exclude_pid, [])
        self.assertEqual(args.reservation_id, "-key")

    def test_abbreviated_join_and_now_flags_are_rejected(self):
        """formal/admission_waiting_set.tla:Request cannot freeze time."""
        for extra in (("--join",), ("--no", NOW.isoformat())):
            with self.subTest(extra=extra), self.assertRaises(SystemExit):
                admission._parser().parse_args(self.argv("a", extra=extra))
        with self.assertRaises(SystemExit):
            admission._parser().parse_args(["waiting", "--no", "x"])

    def test_join_excludes_active_caller_from_earlier_head(self):
        """formal/admission_waiting_set.tla:Request/FreeSlot excludes caller."""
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

        formal/admission_waiting_set.tla:Request requires an answer; only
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

    def test_join_set_judges_with_the_callers_exclusions_first(self):
        """The pre-join judgement excludes the caller as decide does.

        The caller holds the only slot of pool one, so counting it hides
        the stale meter of pool two; excluded, the meter is no answer, and
        nothing is written (formal/admission_waiting_set.tla:Request).
        """
        self.free_pool()
        with (self.root / "pools.toml").open("a", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "two"\nkind = "session"\n'
                    'providers = ["test"]\ntarget = 95\n')
        self.history = [reading("two", 30, 10)]
        self.save_history()
        caller = self.proc / "987650"
        caller.mkdir()
        (caller / "cmdline").write_bytes(
            b"python3\0foreman.py\0--model\0test/m\0")
        self.publish()
        before = (self.root / "ledger.json").read_bytes()
        status, out, err = self.cli(self.argv("later", extra=(
            "--join-set", "--now", NOW.isoformat(),
            "--running-from-proc", str(self.proc),
            "--exclude-pid", "987650")))
        self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
        self.assertIn("no fresh quota meter for two", err)
        self.assertEqual((self.root / "ledger.json").read_bytes(), before)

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

    def test_hopeless_at_target_and_probe_never_changes_meters(self):
        """formal/admission_waiting_set.tla:Hopeless uses reset predicate."""
        self.history[0]["used_pct"] = 95
        for bound in (None, 0):
            with self.subTest(bound=bound):
                self.join("head", bound=bound)
                before = copy.deepcopy(self.ledger.body)
                self.assertTrue(admission._hopeless(
                    self.ledger, "head", self.contexts["head"], NOW))
                self.assertEqual(self.ledger.body, before)

    def test_mark_refusal_does_not_block_other_work(self):
        """formal/admission_waiting_set.tla:Blocks is pool, not job refusal."""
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

    def test_api_ledger_refusal_reaches_walk_as_no_answer(self):
        """A poisoned credit ledger is no answer, not a model mark."""
        path = self.root / "pools.toml"
        path.write_text(path.read_text(encoding="utf-8").replace(
            'providers = ["test"]', 'providers = ["test", "api"]'),
            encoding="utf-8")
        credit = self.root / "api.json"
        credit.write_text("{}", encoding="utf-8")
        (self.root / "api.json.poisoned").write_text(
            "unaccounted spend", encoding="utf-8")
        self.join("head")
        self.join("same")
        self.join("other", pools=("two",))
        self.ledger.waiting()["head"]["argv"][2] = "api/model"
        self.ledger.waiting()["head"]["argv"] += [
            "--api-ledger", str(credit)]
        self.ledger.waiting()["other"]["argv"][2] = "other/m"
        context = admission._waiting_context(
            "head", self.ledger.waiting()["head"], NOW, io.StringIO())
        self.assertIn("unaccounted spend", context["refusal"])

        def judge(key, entry, now):
            return admission._waiting_context(key, entry, now, io.StringIO())

        reserved, reasons = admission.decide(self.ledger, judge, NOW)
        # same is judged on pool one alone, which the api provider
        # paces; head holds no pool.
        self.assertEqual(reserved, ["other"])
        self.assertIn("unaccounted spend", reasons["head"])
        self.assertNotIn("behind head", reasons["same"])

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

    def test_judged_pools_replace_join_time_pools(self):
        """formal/admission_waiting_set.tla:WalkStep/Slot use PoolsOf now."""
        self.join("head", bound=10)
        self.join("later", pools=("two",))
        self.ledger.waiting()["later"]["argv"][2] = "other/m"
        path = self.root / "pools.toml"
        path.write_text(path.read_text(encoding="utf-8").replace(
            'providers = ["other"]', 'providers = ["test", "other"]'),
            encoding="utf-8")

        def judge(key, entry, now):
            return admission._waiting_context(key, entry, now, io.StringIO())

        reserved, reasons = admission.decide(self.ledger, judge, NOW)
        self.assertEqual(reserved, [])
        self.assertEqual(reasons["later"], "blocked behind head")
        argv = self.ledger.waiting()["head"]["argv"]
        argv[argv.index("--cost-bound-points") + 1] = "1"
        self.assertEqual(admission.decide(self.ledger, judge, NOW)[0],
                         ["head", "later"])
        self.assertEqual(self.ledger.body["reservations"]["head"]["slot_pools"],
                         ["one", "two"])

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
        """formal/admission_waiting_set.tla:Request/Fail, holder identity."""
        self.free_pool()
        self.assertEqual(self.join_cli("head"), (
            0, "admitted: test/m\nreservation: head\n", ""))
        self.assertEqual(self.saved().body["reservations"]["head"]["holder"],
                         {"pid": os.getppid(), "start_time": "100"})

    def test_dead_holder_is_released_by_the_next_decide(self):
        """formal/admission_waiting_set.tla:Fail/ServedWhenFits."""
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
        """formal/admission_waiting_set.tla:Fail releases slots and charges."""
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
        """formal/admission_waiting_set.tla:Slot, no timeout for a start."""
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
        """formal/admission_waiting_set.tla:Fail, identity is not just pid."""
        self.seed_reserved_head()
        self.ledger.body["reservations"]["head"]["holder"] = {
            "pid": os.getppid(), "start_time": "99"}
        self.publish()
        self.assertEqual(self.command(
            "decide", "--running-from-proc", str(self.proc))[1],
                         "reserved: next\n")
        self.assertNotIn("head", self.saved().body["reservations"])

    def test_join_set_releases_a_dead_holder_before_the_walk(self):
        """formal/admission_waiting_set.tla:Fail/Request is one transaction."""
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
        """formal/admission_waiting_set.tla:Slot, NoConcurrencyOverrun.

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
        """formal/admission_waiting_set.tla:Fail, on every check.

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
        """formal/admission_waiting_set.tla:End/Read, not Fail after End."""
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
        """formal/admission_waiting_set.tla:Start/Slot count an entry once."""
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
        """formal/admission_waiting_set.tla:Start/Slot count an entry once.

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

        formal/admission_waiting_set.tla:Start/Slot count a started entry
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

        formal/admission_waiting_set.tla:Start/Slot: on a pool no chain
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

        formal/admission_waiting_set.tla:Fail applies to reserved or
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

        formal/admission_waiting_set.tla:Fail never applies to running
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

        formal/admission_waiting_set.tla:WalkStep: other arrived first and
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

        formal/admission_waiting_set.tla:EventuallyServed: other waits and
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

        formal/admission_waiting_set.tla:Fail/Request: the dead holder is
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

        formal/admission_waiting_set.tla:Read/Request: the join reconciles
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

    def test_join_set_judges_every_pool_behind_a_busy_one(self):
        """A full pool does not hide a later pool's stale meter.

        formal/admission_waiting_set.tla:Request requires an answer on
        every pool the entry draws, whichever pool refuses it first.
        """
        self.free_pool()
        with (self.root / "pools.toml").open("a", encoding="utf-8") as f:
            f.write('[[pool]]\nname = "two"\nkind = "weekly"\n'
                    'providers = ["test"]\ntarget = 95\n')
        self.history = [reading("two", 30, 10)]
        self.save_history()
        running = self.proc / "987650"
        running.mkdir()
        (running / "cmdline").write_bytes(
            b"python3\0foreman.py\0--model\0test/m\0")
        self.publish()
        path = self.root / "ledger.json"
        before = path.read_bytes()
        status, out, err = self.cli(self.argv("later", extra=(
            "--join-set", "--now", NOW.isoformat(),
            "--running-from-proc", str(self.proc))))
        self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
        self.assertIn("no fresh quota meter for two", err)
        self.assertEqual(path.read_bytes(), before)

    def test_join_set_asks_every_pool_after_one_has_no_answer(self):
        """A pool with no answer does not hide a later pool's bad data.

        One's meter is stale; two, a zero-length window, carries an
        unreadable reading. The README and _no_answer say every pool is
        asked, so the refusal names both. A window_seconds that is not a
        length never reaches a pool's answer: read_pools refuses it
        (test_a_bad_window_length_is_refused_where_pools_are_read).
        """
        self.free_pool()
        (self.root / "pools.toml").write_text(
            '[[pool]]\nname = "one"\nkind = "weekly"\n'
            'providers = ["test"]\ntarget = 95\n'
            '[[pool]]\nname = "two"\nkind = "session"\n'
            'providers = ["test"]\nwindow_seconds = 0\n', encoding="utf-8")
        self.history = [reading("one", 30, 10),
                        dict(reading("two", 0, 10), when="yesterday")]
        self.save_history()
        self.publish()
        path = self.root / "ledger.json"
        before = path.read_bytes()
        status, out, err = self.cli(self.argv("later", extra=(
            "--join-set", "--now", NOW.isoformat(),
            "--running-from-proc", str(self.proc))))
        self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
        self.assertIn("no fresh quota meter for one", err)
        self.assertIn("unreadable reading of two", err)
        self.assertEqual(path.read_bytes(), before)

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

    def test_the_credit_pace_line_skips_a_zero_length_window(self):
        """The API credit's pace line holds no zero-length window either."""
        pool = {"name": "free", "kind": "weekly", "providers": ["api"],
                "target": 95, "window_seconds": 0}
        history = [reading("free", 20, 0), reading("free", 0, 99)]
        self.assertIsNone(admission.credit_pace_refusal(
            pool, history, {"cost_bound_points": 2}, NOW))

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

    def test_a_reading_after_now_alone_is_no_answer(self):
        """A fit reading after --now does not stand for one at it.

        The other half of F1200: with no reading of one taken by now,
        the ceiling (budget_refusal), the pick's view (pick_view), check
        --now (which refuses, exit 1, as for no reading at all) and a join
        (exit 3) give no answer, though a reading an hour later fits.
        """
        self.history = [reading("one", -1, 10)]
        self.save_history()
        pool = weekly("one", providers=["test"])
        job = {"cost_bounds": {"one": 2}}
        self.assertIn("no reading of one",
                      admission.budget_refusal(pool, self.history, job, NOW))
        view = admission.pick_view(
            "test/m", [pool], self.history,
            {"version": 1, "reservations": {}, "breaches": {}}, None, [],
            NOW)
        self.assertIn("no reading of one", view["refused"])
        self.assertIsNone(view["window_end"])
        status, out, err = self.cli(self.argv("x", extra=(
            "--now", NOW.isoformat())))
        self.assertEqual((status, out), (1, ""))
        self.assertIn("no reading of one in the last day, which is no "
                      "answer", err)
        self.free_pool()
        (self.root / "pools.toml").write_text(
            '[[pool]]\nname = "one"\nkind = "weekly"\n'
            'providers = ["test"]\ntarget = 95\nconcurrency = 1\n',
            encoding="utf-8")
        self.publish()
        status, out, err = self.join_cli("y")
        self.assertEqual((status, out), (admission.NOT_CAPACITY, ""))
        self.assertIn("no quota window for one", err)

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

    def test_join_decide_and_waiting_judge_an_entry_alike(self):
        """Each failure input has one outcome at every entry point.

        The outcomes: x fits; x waits holding its pools
        (formal/admission_waiting_set.tla:Blocks, PoolsOf[e]); x waits
        holding none, hopeless (Hopeless, whose Blocks is {}) or marked;
        or x has no answer. The model has no entry without an answer: a
        join of one writes nothing, and a stored one is never admitted and
        holds no pool. No answer is judged on every pool, a model mark or
        a busy pool notwithstanding.
        """
        for name, case in self.judgement_cases().items():
            with self.subTest(case=name):
                joined, detail = self.judged_by_join(case)
                waited, waited_detail = self.judged_by_walk(case, "waiting")
                decided, _ = self.judged_by_walk(case, "decide")
                self.assertEqual((joined, waited, decided), (
                    case.outcome, case.outcome,
                    CASE_HELD if case.outcome == CASE_WAITS
                    else CASE_WAITS_HOLDING_NONE
                    if case.outcome == CASE_NO_ANSWER else case.outcome))
                self.assertEqual(detail, waited_detail)
                self.assertNotIn("no answer", detail or "")

    def test_a_pool_with_bad_data_answers_no_job(self):
        """Every job on a pool whose data is bad has no answer.

        A no-answer entry holds no pool, but nothing is admitted on bad
        data: z, unmarked, draws only x's pool bad, and its own judgement
        has no answer, so decide reserves neither.
        """
        default = JudgementCase(CASE_NO_ANSWER)
        for name, case in self.judgement_cases().items():
            if (case.outcome != CASE_NO_ANSWER or case.marks
                    or (case.bad, case.rows) == (default.bad, default.rows)):
                continue
            with self.subTest(case=name):
                self.judgement_fixture(case)
                self.ledger.join("x", "owner", "launch", ["one", "bad"],
                                 self.judgement_argv(case, "x"), NOW)
                self.ledger.join("z", "owner", "launch", ["bad"], self.argv(
                    "z", which=("--pool", "bad")), NOW)
                self.publish()
                status, out, err = self.command(
                    "decide", "--running-from-proc", str(self.proc))
                self.assertEqual((status, out), (0, ""), err)
                status, out, err = self.command(
                    "waiting", "--running-from-proc", str(self.proc))
                self.assertEqual(status, 0, err)
                reasons = dict(
                    line.removeprefix("waiting: ").split(" (launch): ")
                    for line in out.splitlines())
                self.assertTrue(reasons["z"].startswith("no answer: "),
                                reasons)

    def test_an_entry_with_no_answer_walks_last(self):
        """An entry with no answer walks last.

        Of x, of class 1, and y, of class 2, the waiting view walks x first
        unless x has no answer.
        """
        for name, case in self.judgement_cases().items():
            with self.subTest(case=name):
                self.judgement_fixture(case)
                for key, rank, pools in (("x", "1", ["one", "bad"]),
                                         ("y", "2", ["one"])):
                    argv = self.judgement_argv(case if key == "x" else None,
                                               key)
                    argv[argv.index("--priority") + 1] = rank
                    self.ledger.join(key, "owner", "launch", pools, argv, NOW)
                self.publish()
                status, out, err = self.command(
                    "waiting", "--running-from-proc", str(self.proc))
                self.assertEqual(status, 0, err)
                order = [line.removeprefix("waiting: ").split(" ")[0]
                         for line in out.splitlines()]
                self.assertEqual(order, ["y", "x"] if (
                    case.outcome == CASE_NO_ANSWER) else ["x", "y"])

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

        formal/admission_waiting_set.tla:Request joins an absent entry; the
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

    def test_hopeless_ignores_readings_after_now(self):
        """formal/admission_waiting_set.tla:Hopeless reads this window.

        Under --now a later reading is not yet taken: the job fits the
        reading at now, so it is not hopeless.
        """
        self.history.append(reading("one", -1, 94))
        self.join("head", bound=2)
        self.assertFalse(admission._hopeless(
            self.ledger, "head", self.contexts["head"], NOW))

    def test_live_claims_rank_but_expired_claims_do_not(self):
        """formal/admission_waiting_set.tla:PriorityOrder, live claims."""
        self.join("old", **{"class": 2})
        self.join("expired", work_claims=[{
            "owner": "x", "priority": 1, "expires_at": NOW.isoformat()}])
        self.join("live", work_claims=[{"owner": "x", "priority": 1}])
        self.assertEqual(self.walk()[0], ["live", "old", "expired"])

    def test_arrival_orders_equal_ranks_not_kind(self):
        """formal/admission_waiting_set.tla:OwnTurnFirst; no kind tier."""
        for key, kind in (("launch", "launch"), ("turn", "turn"),
                          ("launch2", "launch"), ("turn2", "turn")):
            self.join(key, bound=1, kind=kind)
        self.assertEqual(self.walk()[0],
                         ["launch", "turn", "launch2", "turn2"])

    def test_hard_hold_blocks_shared_pools_only(self):
        """formal/admission_waiting_set.tla:PriorityOrder."""
        self.join("head", 30)
        self.contexts["head"]["running"] = ["test/m"]
        self.contexts["head"]["pools"] = [dict(self.pools[0], concurrency=1)]
        self.join("same")
        self.join("other", pools=("two",))
        reserved, reasons = self.walk()
        self.assertEqual(reserved, ["other"])
        self.assertIn("concurrency", reasons["head"])
        self.assertIn("blocked behind head", reasons["same"])

    def test_one_walk_reserves_as_many_as_fit_and_never_twice(self):
        """formal/admission_waiting_set.tla:ServedWhenFits."""
        self.join("a")
        self.join("b")
        self.assertEqual(self.walk()[0], ["a", "b"])
        self.assertEqual(self.ledger.reserved("one"), 4)
        self.assertEqual(self.walk(), ([], {}))
        self.assertEqual(self.ledger.waiting(), {})

    def test_hopeless_keeps_place_and_runs_first_at_reset(self):
        """formal/admission_waiting_set.tla:PassedServedAtReset."""
        self.join("large", 36)
        arrival = self.ledger.waiting()["large"]["arrival"]
        self.join("small", 1)
        self.assertEqual(self.walk()[0], ["small"])
        self.assertEqual(self.ledger.waiting()["large"]["arrival"], arrival)
        reset = admission.parse_time(RESETS)
        self.history.append({"pool": "one", "when": reset.isoformat(),
                             "used_pct": 0, "resets": (reset +
                             datetime.timedelta(days=7)).isoformat()})
        self.join("later", 1)
        self.assertEqual(self.walk(reset)[0], ["large"])

    def test_pace_only_is_not_hopeless_and_blocks_ordinary_work(self):
        """formal/admission_waiting_set.tla:PacedBlocks/PacedNeverHopeless."""
        self.join("paced", 10)
        self.join("small", 1)
        reserved, reasons = self.walk()
        self.assertEqual(reserved, [])
        self.assertIn("pace line", reasons["paced"])
        self.assertIn("blocked behind paced", reasons["small"])
        self.assertEqual(set(self.ledger.waiting()), {"paced", "small"})

    def test_exempt_passes_pace_hold_but_not_hard_hold(self):
        """formal/admission_waiting_set.tla:DutyAdmitted."""
        self.join("paced", 10)
        self.join("outage", 1, outage="F995")
        self.assertEqual(self.walk()[0], ["outage"])
        self.join("exempt", 1, deciding=True, **{"class": 1})
        self.contexts["paced"]["job"]["class"] = 1
        self.contexts["paced"]["running"] = ["test/m"]
        self.contexts["paced"]["pools"] = [dict(self.pools[0], concurrency=1)]
        reserved, reasons = self.walk()
        self.assertEqual(reserved, [])
        self.assertIn("blocked behind paced", reasons["exempt"])

    def test_a_deciding_review_of_any_class_passes_a_week_pace_hold(self):
        """formal/admission_waiting_set.tla:DutyAdmitted, by the stopgap.

        week_pace_exempt leaves a deciding review that is not a turn
        alone on a week pool's pace line, so it passes another entry's
        paced hold there; a deciding turn of class 3 does not.
        """
        self.join("paced", 10)
        self.join("turn", 1, deciding=True, job_kind="turn/x")
        self.join("review", 1, deciding=True)
        reserved, reasons = self.walk()
        self.assertEqual(reserved, ["review"])
        self.assertIn("blocked behind paced", reasons["turn"])

    def test_ordinary_work_waits_behind_a_paced_hold_on_an_unchained_pool(
            self):
        """formal/admission_waiting_set.tla:WalkStep, Exempt by the entry.

        A paced entry blocks every pool it draws, one that no chain draws
        too: ordinary work there waits behind it, though that pool's own
        pace line would leave the work alone.
        """
        self.pools.append(weekly("u", providers=["test"], chained=False))
        self.history.append(reading("u", 0, 60))
        self.join("paced", 10, pools=("one", "u"))
        self.join("ordinary", 1, pools=("u",))
        reserved, reasons = self.walk()
        self.assertEqual(reserved, [])
        self.assertIn("pace line", reasons["paced"])
        self.assertEqual(reasons["ordinary"], "blocked behind paced")

    def test_ordinary_work_waits_behind_a_paced_hold_on_unchained_credit(
            self):
        """formal/admission_waiting_set.tla:WalkStep, Exempt by the entry.

        As on a week pool: an API credit that no chain draws exempts no
        job by that fact. The paced entry is paced on a chained credit
        and holds the unchained one it also draws.
        """
        self.pools += [
            {"name": CREDIT, "kind": "monthly", "target": 99,
             "meter": "console_balance", "providers": ["api"]},
            {"name": "unchained credit", "kind": "monthly", "target": 99,
             "meter": "console_balance", "providers": ["api"],
             "chained": False}]
        rows = credit_history()
        self.history.extend(
            rows + [dict(row, pool="unchained credit") for row in rows])
        self.join("paced", 20, pools=(CREDIT, "unchained credit"))
        self.join("ordinary", 1, pools=("unchained credit",))
        reserved, reasons = self.walk(CREDIT_NOW)
        self.assertEqual(reserved, [])
        self.assertIn("pace line of 77.6%", reasons["paced"])
        self.assertEqual(reasons["ordinary"], "blocked behind paced")

    def test_the_credit_keeps_its_class_gate_for_a_pace_hold(self):
        """formal/admission_waiting_set.tla:DutyAdmitted, on the credit.

        credit_pace_refusal keeps pace_exempt, so a deciding review of
        class 3 waits behind another entry's paced hold on the credit.
        """
        self.pools.append({"name": CREDIT, "kind": "monthly", "target": 99,
                           "meter": "console_balance", "providers": ["api"]})
        self.history.extend(credit_history())
        self.join("paced", 20, pools=(CREDIT,))
        self.join("review", 1, pools=(CREDIT,), deciding=True)
        reserved, reasons = self.walk(CREDIT_NOW)
        self.assertEqual(reserved, [])
        self.assertIn("pace line of 77.6%", reasons["paced"])
        self.assertIn("blocked behind paced", reasons["review"])

    def test_join_set_waits_behind_head_and_legacy_check_is_unchanged(self):
        """formal/admission_waiting_set.tla:Request/PriorityOrder."""
        self.join("head", 10)
        self.publish()
        status, out, err = self.cli(self.argv("new", extra=(
            "--join-set", "--now", NOW.isoformat())))
        self.assertEqual((status, out), (1, ""))
        self.assertIn("waiting as entry new: blocked behind head", err)
        status, out, err = self.cli(self.argv("legacy", extra=(
            "--now", NOW.isoformat())))
        self.assertEqual((status, out, err),
                         (0, "admitted: test/m\nreservation: legacy\n", ""))

    def test_waiting_is_read_only_in_walk_order_and_cancel_removes(self):
        """formal/admission_waiting_set.tla:Cancel/PriorityOrder."""
        self.join("head", 10)
        self.join("next", 1)
        self.publish()
        path = self.root / "ledger.json"
        before = path.read_bytes()
        status, out, err = self.command("waiting")
        self.assertEqual((status, err), (0, ""))
        self.assertLess(out.index("head"), out.index("next"))
        self.assertIn("pace line", out)
        self.assertIn("blocked behind head", out)
        self.assertEqual(path.read_bytes(), before)
        self.assertEqual(self.command("cancel", "head")[0], 0)
        self.assertEqual(self.command("cancel", "head")[0], 1)
        self.assertNotIn("head", admission_reservations.read(
            str(path)).waiting())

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

    def test_a_served_mark_lasts_to_its_latest_window_end(self):
        """A served mark is kept to its charges' latest window end.

        A charge whose window ends 20 days after the decision, past
        EVENT_RETENTION, keeps the mark a day past the retention, until
        that end. At 0% used, the job fits the pool's pace line so early in
        a window that long.
        """
        self.join("k")
        self.contexts["k"]["history"] = [
            reading("one", 0, 0, resets="2026-11-24T12:00:00Z")]
        admission.decide(self.ledger, self.judge, NOW,
                         admission_reservations.process_holder(os.getpid()))
        self.ledger.fail("k")
        self.ledger.reconcile(NOW + admission_reservations.EVENT_RETENTION
                              + datetime.timedelta(days=1))
        self.assertIn("k", self.ledger.body["served"])
        self.ledger.reconcile(NOW + datetime.timedelta(days=21))
        self.assertNotIn("k", self.ledger.body["served"])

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
        """formal/admission_waiting_set.tla:Decide/ServedWhenFits."""
        self.join("a")
        self.join("b")
        self.publish()
        status, out, err = self.command("decide")
        self.assertEqual((status, out), (0, "reserved: a\nreserved: b\n"))
        self.assertEqual(err, "admission: decide event reading\n")
        self.assertEqual(self.command("decide")[1], "")
        self.assertEqual(self.command("decide", "--event", "cancel"),
                         (0, "", "admission: decide event cancel\n"))

    def test_waiting_prints_the_validated_walk_order(self):
        """An entry that fails validation walks after every answered one.

        It has no answer, in `waiting` as in decide.
        formal/admission_waiting_set.tla:PriorityOrder; the README says
        `waiting` prints entries in walk order. broken, of class 1, arrives
        first, so neither its rank nor its arrival puts it last.
        """
        self.join("broken", bound=-1)
        self.join("first")
        argv = self.ledger.waiting()["broken"]["argv"]
        argv[argv.index("--priority") + 1] = "1"
        self.publish()
        status, out, err = self.command("waiting")
        self.assertEqual((status, err), (0, ""))
        self.assertIn("invalid whole-job cost envelope", out)
        self.assertLess(out.index("first"), out.index("broken"))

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
        for fault in ("unknown-pool", "missing-file", "queue", "argv"):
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
                elif fault == "queue":
                    entry["argv"] += ["--queued", "null"]
                    reason = "invalid waiting queue"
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

    def test_unjudgeable_entry_walks_last_holding_nothing(self):
        """An unjudgeable entry of class 1 walks last and holds nothing."""
        self.join("broken", **{"class": 1})
        self.join("better", **{"class": 2})
        self.join("later")
        self.contexts["broken"]["bound"] = -1
        reserved, reasons = self.walk()
        self.assertEqual(reserved, ["better", "later"])
        self.assertIn("ValueError", reasons["broken"])

    def test_check_kinds_are_launch_or_turn_and_parent_is_rejected(self):
        """formal/admission_waiting_set.tla:Request, launch or turn here."""
        for key, extra in (("launch", ()), ("turn", ("--turn", "warm"))):
            status, out, err = self.cli(self.argv(key, bound=10, extra=(
                "--join-set", "--now", NOW.isoformat(), *extra)))
            self.assertEqual(status, 1)
            ledger = admission_reservations.read(str(self.root / "ledger.json"))
            self.assertEqual(ledger.waiting()[key]["kind"], key)
        with self.assertRaises(SystemExit) as error:
            admission._parser().parse_args(self.argv("screen", extra=(
                "--parent", "F158")))
        self.assertEqual(error.exception.code, 2)


class CeilingTest(unittest.TestCase):

    def test_the_reserve_shrinks_the_target_over_the_week(self):
        pool = {"target": 99, "reserve": 10}
        resets = "2026-11-06T12:00:00Z"
        # A full week left: 99 - 10. Half left: 99 - 5. At the reset: 99.
        for left, want in ((168, 89.0), (84, 94.0), (0, 99.0), (500, 89.0)):
            now = admission.parse_time(resets) - datetime.timedelta(
                hours=left)
            self.assertAlmostEqual(
                admission.pool_target(pool, resets, now), want)

    def test_the_last_day_drops_the_reserve_and_ramps_to_99(self):
        # docs/rules/process/pace-claude-quota.md: until the last 24 hours
        # before the reset the ceiling is target less reserve times the
        # share of the time left until then; in them it is 99.
        pool = {"target": 95, "reserve": 10, "ramp_hours": 24,
                "ramp_target": 99}
        resets = "2026-11-06T12:00:00Z"
        for left, want in ((168, 85.0), (96, 90.0), (24.5, 94.965278),
                           (24, 99.0), (1, 99.0), (0, 99.0), (500, 85.0)):
            now = admission.parse_time(resets) - datetime.timedelta(
                hours=left)
            self.assertAlmostEqual(
                admission.pool_target(pool, resets, now), want, places=5,
                msg=left)

    def test_a_ramp_as_long_as_the_period_keeps_the_whole_reserve(self):
        pool = {"target": 95, "reserve": 10, "ramp_hours": 168,
                "period_hours": 168, "ramp_target": 99}
        resets = "2026-11-06T12:00:00Z"
        for left, want in ((200, 85.0), (168, 99.0)):
            now = admission.parse_time(resets) - datetime.timedelta(
                hours=left)
            self.assertAlmostEqual(
                admission.pool_target(pool, resets, now), want, msg=left)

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

    def test_a_pool_without_a_reserve_keeps_its_target(self):
        self.assertEqual(admission.pool_target(
            {"target": 95}, RESETS, NOW), 95)
        self.assertEqual(admission.pool_target({}, RESETS, NOW),
                         admission.DEFAULT_TARGET)

class TurnTest(unittest.TestCase):
    """A coordinator's turn is admitted like any job: warm or cold names its
    job kind (--job-kind's default), never an exemption."""

    def test_a_turn_stops_at_the_ceiling(self):
        history = [reading("Claude week", 3, 89.0),
                   reading("Claude week", 0, 95.0)]
        decision = admission.admit(
            weekly(), history, {"priority": 3, "job_kind": "turn/warm"}, [],
            [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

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


class DispatchPaceTest(unittest.TestCase):
    """F1263 (russ, 2026-11-28: "Exempt dispatching turns"): a
    coordinator's turn passes its seat's week pace line while a worker
    pool sits idle with room, and the ceiling still applies; an exempt
    turn holds the pool's free slot while it runs, and a coordinator whose
    exempt turn launched nothing there is exempt for no pool until a turn
    of it launches on a worker pool (the F1264 outage;
    formal/admission_dispatch_pace.tla).

    Brooks, Gray and Abbe turn on the seat's week, at 80% against a line
    of 67.9% (48 hours before its reset) and a ceiling of 95%; their
    workers route to Yubaba, one slot and no meter.
    """

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = pathlib.Path(temp.name)
        self.pools(80.0)
        (self.root / "chains.toml").write_text(
            '[dcfs-implementer]\nmodels = ["yubaba/m", "seat/m"]\n',
            encoding="utf-8")
        sessions = self.root / "sessions"
        sessions.mkdir()
        self.states = {}
        for name, number in (("brooks", 15), ("gray", 17), ("abbe", 31)):
            state = sessions / ("foreman-%d.session.json" % number)
            state.write_text(json.dumps({"model": "seat/m",
                                         "backend": "opencode"}),
                             encoding="utf-8")
            self.states[name] = str(state)
        (self.root / "efforts.md").write_text(
            "| product | Brooks (foreman-15) |\n"
            "| durability | Gray (foreman-17) |\n"
            "| quota | Abbe (foreman-31) |\n", encoding="utf-8")
        (self.root / "classes.toml").write_text(
            'class3 = ["brooks", "gray", "abbe"]\n', encoding="utf-8")
        (self.root / "deferred").mkdir()

    def pools(self, seat_used, worker=None):
        """The seat's week read at `seat_used`; `worker` is the worker
        pools' TOML, Yubaba's by default."""
        (self.root / "pools.toml").write_text(
            '[[pool]]\nname = "seat week"\nkind = "weekly"\ntarget = 95\n'
            'providers = ["seat"]\n\n'
            + (worker or self.yubaba()), encoding="utf-8")
        (self.root / "history.json").write_text(json.dumps(
            [reading("seat week", 1, seat_used),
             reading("seat week", 0, seat_used)]), encoding="utf-8")

    @staticmethod
    def yubaba(concurrency="concurrency = 1\n"):
        """Yubaba's TOML, with `concurrency` its concurrency line."""
        return ('[[pool]]\nname = "Yubaba"\nkind = "session"\n'
                'meter = "availability_mark"\n' + concurrency
                + 'providers = ["yubaba"]\n')

    def two_worker_pools(self):
        """Yubaba and Cloud, both chained, with Brooks's turn t1 exempt
        for Cloud (the first idle pool by name) and fed nothing.

        Returns the worker pools' TOML, for self.pools.
        """
        worker = (self.yubaba() + '\n[[pool]]\nname = "Cloud"\n'
                  'kind = "session"\nmeter = "availability_mark"\n'
                  'concurrency = 1\nproviders = ["cloud"]\n')
        self.pools(80.0, worker=worker)
        (self.root / "chains.toml").write_text(
            '[dcfs-implementer]\nmodels = ["yubaba/m", "cloud/m", '
            '"seat/m"]\n', encoding="utf-8")
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assertEqual(self.turns()["t1"]["pool"], "Cloud")
        self.complete("t1")
        return worker

    def proc(self, stats):
        """A tree for --running-from-proc in which pid `p` started at
        `stats[p]`, or has a stat that cannot be parsed where that is
        None."""
        root = self.root / "proc"
        root.mkdir(exist_ok=True)
        for pid, start in stats.items():
            directory = root / str(pid)
            directory.mkdir(exist_ok=True)
            (directory / "stat").write_text(
                "garbage\n" if start is None else
                "%d (drainer) S %s %s 0 0\n" % (pid, " ".join(["0"] * 18),
                                                start), encoding="utf-8")
        return str(root)

    def turns(self):
        """The open coordinator turns the ledger keeps."""
        return json.loads(
            (self.root / "reservations.json").read_text())["turns"]

    def check(self, *extra, model="seat/m"):
        out, err = io.StringIO(), io.StringIO()
        code = admission.main(
            ["check", "--model", model, "--priority", "3",
             "--pools", str(self.root / "pools.toml"),
             "--history", str(self.root / "history.json"),
             "--reservations", str(self.root / "reservations.json"),
             "--availability", str(self.root / "marks.json"),
             "--chains", str(self.root / "chains.toml"),
             "--classes", str(self.root / "classes.toml"),
             "--cost-bound-points", "1", "--now", "2026-11-04T12:00:00Z",
             *extra], out, err)
        return code, err.getvalue()

    def turn(self, name, key, *extra, model="seat/m"):
        """The check of `name`'s turn on `model` under reservation `key`,
        as foreman_session.admission_refusal asks it."""
        sessions = str(self.root / "sessions")
        return self.check(
            "--turn", "warm", "--coordinator", name, "--reservation-id", key,
            "--chain-from", sessions, "--session-state", self.states[name],
            "--efforts", str(self.root / "efforts.md"),
            "--deferred-launches", str(self.root / "deferred"), *extra,
            model=model)

    def complete(self, key):
        self.assertEqual(admission.main(
            ["reservation-complete", "--reservation-id", key,
             "--reservations", str(self.root / "reservations.json"),
             "--now", "2026-11-04T12:00:00Z"],
            io.StringIO(), io.StringIO()), 0)

    def assert_paced(self, result):
        code, why = result
        self.assertEqual(code, 1, why)
        self.assertIn("pace line", why)

    def assert_no_answer(self, result):
        code, why = result
        self.assertEqual(code, admission.NOT_CAPACITY, why)
        self.assertIn("gave no answer", why)

    def test_a_turn_passes_the_pace_line_while_a_worker_pool_idles(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))

    def test_the_ceiling_still_refuses_a_dispatching_turn(self):
        self.pools(95.0)
        code, why = self.turn("brooks", "t1")
        self.assertEqual(code, 1)
        self.assertIn("ceiling", why)

    def test_a_turn_is_paced_while_its_worker_pool_is_busy(self):
        self.assert_paced(self.turn("brooks", "t1", "--running", "yubaba/m"))

    def test_a_turn_is_paced_while_a_worker_holds_the_pools_slot(self):
        # A worker's slot, as a launch under a coordinator holds it.
        code, why = self.check("--reservation-id", "job-1", "--hold-slot",
                               model="yubaba/m")
        self.assertEqual(code, 0, why)
        self.assert_paced(self.turn("brooks", "t1"))

    def test_a_turn_with_no_seat_is_paced(self):
        # A check that names no session state is no coordinator's turn.
        self.assert_paced(self.check("--turn", "warm", "--reservation-id",
                                     "t1"))

    def test_a_marked_worker_pool_is_not_idle(self):
        # The pool's chained models are yubaba/m and every other Yubaba
        # model the repository's chains name, so only the provider's mark
        # blocks them all.
        (self.root / "marks.json").write_text(json.dumps({"marks": {
            "yubaba": {"until": RESETS, "reason": "fixture"}}}),
            encoding="utf-8")
        self.assert_paced(self.turn("brooks", "t1"))

    def test_a_worker_pool_ahead_of_its_own_line_is_not_idle(self):
        self.pools(80.0, worker='[[pool]]\nname = "Plus week"\n'
                   'kind = "weekly"\ntarget = 95\nproviders = ["yubaba"]\n')
        history = json.loads((self.root / "history.json").read_text())
        history += [reading("Plus week", 1, 80.0),
                    reading("Plus week", 0, 80.0)]
        (self.root / "history.json").write_text(json.dumps(history),
                                                encoding="utf-8")
        self.assert_paced(self.turn("brooks", "t1"))

    def test_a_worker_pool_whose_sibling_window_is_spent_is_not_idle(self):
        # Yubaba's models draw its week too, which is past its ceiling, so
        # no worker job could run on Yubaba.
        self.pools(80.0, worker=self.yubaba() + '\n[[pool]]\n'
                   'name = "Yubaba week"\nkind = "weekly"\ntarget = 95\n'
                   'providers = ["yubaba"]\n')
        history = json.loads((self.root / "history.json").read_text())
        history += [reading("Yubaba week", 1, 96.0),
                    reading("Yubaba week", 0, 96.0)]
        (self.root / "history.json").write_text(json.dumps(history),
                                                encoding="utf-8")
        self.assert_paced(self.turn("brooks", "t1"))

    def test_a_turn_whose_drainer_is_gone_is_paced(self):
        # check's parent is the turn's drainer; this tree has no process.
        self.assert_paced(self.turn("brooks", "t1", "--running-from-proc",
                                    self.proc({})))

    def test_a_turn_whose_drainers_stat_is_malformed_is_refused(self):
        # A malformed stat is no answer, as for a reservation's holder
        # (admission_reservations.process_start_time).
        self.assert_no_answer(self.turn(
            "brooks", "t1", "--running-from-proc",
            self.proc({os.getppid(): None})))

    def test_an_exempt_turn_records_its_seat_pool_and_drainer(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assertEqual(self.turns(), {"t1": {
            "seat": "brooks", "pool": "Yubaba", "draws": ["seat week"],
            "holder": admission_reservations.live_holder(os.getppid())}})

    def test_a_turn_whose_draws_are_not_a_list_is_refused(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        path = self.root / "reservations.json"
        body = json.loads(path.read_text())
        body["turns"]["t1"]["draws"] = "seat week"
        path.write_text(json.dumps(body), encoding="utf-8")
        code, why = self.turn("gray", "t2")
        self.assertEqual(code, admission.NOT_CAPACITY, why)

    def test_an_exempt_turn_holds_the_idle_pools_slot(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assert_paced(self.turn("gray", "t2"))

    def test_a_completed_exempt_turn_frees_the_slot(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.complete("t1")
        self.assertEqual(self.turn("gray", "t2"), (0, ""))

    def test_a_dead_drainers_exempt_turn_holds_no_slot(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        path = self.root / "reservations.json"
        body = json.loads(path.read_text())
        # This process did not start at tick 0: the turn's drainer is gone.
        body["turns"]["t1"]["holder"] = {"pid": os.getpid(),
                                         "start_time": "0"}
        path.write_text(json.dumps(body), encoding="utf-8")
        self.assertEqual(self.turn("gray", "t2"), (0, ""))
        self.assertNotIn("t1", self.turns())

    def test_a_malformed_stat_of_an_exempt_turns_drainer_is_refused(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        path = self.root / "reservations.json"
        body = json.loads(path.read_text())
        body["turns"]["t1"]["holder"] = {"pid": 4242, "start_time": "7"}
        path.write_text(json.dumps(body), encoding="utf-8")
        proc = self.proc({os.getppid(): "100", 4242: None})
        self.assert_no_answer(self.turn("gray", "t2", "--running-from-proc",
                                        proc))
        self.assertIn("t1", self.turns())

    def test_a_dead_workers_reservation_fails_beside_an_open_turn(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        code, why = self.check("--reservation-id", "job-1", "--hold-slot",
                               model="yubaba/m")
        self.assertEqual(code, 0, why)
        path = self.root / "reservations.json"
        body = json.loads(path.read_text())
        # This process did not start at tick 0: the worker's foreman is
        # gone, and no running job carries job-1.
        body["reservations"]["job-1"]["holder"] = {"pid": os.getpid(),
                                                   "start_time": "0"}
        path.write_text(json.dumps(body), encoding="utf-8")
        # Brooks's turn still holds Yubaba's slot.
        self.assert_paced(self.turn("gray", "t2"))
        body = json.loads(path.read_text())
        self.assertNotIn("job-1", body["reservations"])
        self.assertIn("t1", body["turns"])

    def test_an_exempt_turn_that_fed_nothing_is_not_exempt_again(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.complete("t1")
        self.assert_paced(self.turn("brooks", "t2"))
        # Another coordinator's exemption is its own.
        self.assertEqual(self.turn("gray", "t3"), (0, ""))

    def test_an_exempt_turn_that_fed_nothing_bars_every_pool(self):
        # F1264 outage: a second idle pool, Yubaba, gives Brooks no second
        # exempt turn after its turn for Cloud fed nothing.
        self.two_worker_pools()
        self.assert_paced(self.turn("brooks", "t2"))

    def launch_under_the_line(self, worker, turn, job, model):
        """Run Brooks's `turn` under its line and launch `job` on `model`.

        The pools read 10% for the turn and 80% again after it.
        """
        self.pools(10.0, worker=worker)
        self.assertEqual(self.turn("brooks", turn), (0, ""))
        self.assertEqual(self.check(
            "--reservation-id", job, "--coordinator", "brooks",
            "--dispatching-turn", turn, model=model), (0, ""))
        self.complete(job)
        self.complete(turn)
        self.pools(80.0, worker=worker)

    def test_one_launch_feeds_a_seat_with_two_unfed_pools(self):
        # F1264: Brooks has two unfed pools, Cloud from t1 and Yubaba
        # from t0, a record of the code before the stop. A launch on
        # Yubaba feeds both, so t3 is exempt again.
        worker = self.two_worker_pools()
        path = self.root / "reservations.json"
        body = json.loads(path.read_text())
        body["exemptions"]["brooks"]["Yubaba"] = {"turn": "t0",
                                                  "fed": False}
        path.write_text(json.dumps(body), encoding="utf-8")
        self.launch_under_the_line(worker, "t2", "job-1", "yubaba/m")
        self.assertEqual(self.turn("brooks", "t3"), (0, ""))

    def test_a_launch_on_any_pool_feeds_every_pool_of_the_seat(self):
        # F1264: Brooks's exempt turn for Cloud fed nothing; a turn under
        # its line then launches on Yubaba, which feeds Cloud too. Yubaba
        # is busy at t3, so only Cloud can make t3 exempt.
        worker = self.two_worker_pools()
        self.launch_under_the_line(worker, "t2", "job-1", "yubaba/m")
        self.assertEqual(self.turn("brooks", "t3", "--running", "yubaba/m"),
                         (0, ""))

    def test_a_pool_the_turn_itself_draws_holds_its_slot_for_it(self):
        # F1264 (Main, 2026-11-28, row F1264: "a pool whose slot the
        # judged turn itself takes isn't free for it"): Brooks's turn runs
        # on seat/shared, which takes Shared's one slot, so a worker on
        # yubaba/m, which draws Shared too, could not run, and Yubaba is
        # not idle for it.
        self.pools(80.0, worker=self.yubaba() + '\n[[pool]]\n'
                   'name = "Shared"\nkind = "session"\n'
                   'meter = "availability_mark"\nconcurrency = 1\n'
                   'routes = ["yubaba/m", "seat/shared"]\n')
        pathlib.Path(self.states["brooks"]).write_text(
            json.dumps({"model": "seat/shared", "backend": "opencode"}),
            encoding="utf-8")
        self.assert_paced(self.turn("brooks", "t1", model="seat/shared"))

    def test_a_launch_by_its_turn_restores_the_exemption(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assertEqual(self.check(
            "--reservation-id", "job-1", "--coordinator", "brooks",
            "--dispatching-turn", "t1", model="yubaba/m"), (0, ""))
        self.complete("job-1")
        self.complete("t1")
        self.assertEqual(self.turn("brooks", "t2"), (0, ""))

    def test_a_launch_after_its_turn_ended_feeds_nothing(self):
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.complete("t1")
        self.assertEqual(self.check(
            "--reservation-id", "job-1", "--coordinator", "brooks",
            "--dispatching-turn", "t1", model="yubaba/m"), (0, ""))
        self.complete("job-1")
        self.assert_paced(self.turn("brooks", "t2"))

    def launch_on_the_seat(self, turn, job):
        """Launch `job` on seat/m for Brooks's open `turn`, then end both.

        The week reads 10% for the launch, so its line admits it, and 80%
        again after it.
        """
        self.pools(10.0)
        self.assertEqual(self.check(
            "--reservation-id", job, "--coordinator", "brooks",
            "--dispatching-turn", turn), (0, ""))
        self.complete(job)
        self.complete(turn)
        self.pools(80.0)

    def test_a_launch_on_the_seat_alone_feeds_nothing(self):
        # F1264 (Main, 2026-11-28, row F1264: "until a turn of it launches
        # work on any idle pool"; that a pool the turn draws itself is no
        # idle pool here is Erlang's reading, not Main's words): Brooks's
        # exempt turn for Yubaba launches only a job on seat/m, which
        # draws the seat's week, a pool the turn draws itself.
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.launch_on_the_seat("t1", "job-1")
        self.assert_paced(self.turn("brooks", "t2"))

    def test_a_turn_recorded_with_no_draws_is_fed_by_any_launch(self):
        # A turn recorded before the ledger kept its draws still loads and
        # is read as drawing none, so a launch on the seat feeds it, as
        # every launch did then.
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        path = self.root / "reservations.json"
        body = json.loads(path.read_text())
        del body["turns"]["t1"]["draws"]
        path.write_text(json.dumps(body), encoding="utf-8")
        self.launch_on_the_seat("t1", "job-1")
        self.assertEqual(self.turn("brooks", "t2"), (0, ""))

    def test_a_turn_under_the_line_takes_no_slot(self):
        # Under its line the turn needs no exemption, so it holds no slot
        # and records nothing that would pace its coordinator later.
        self.pools(10.0)
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.pools(80.0)
        self.assertEqual(self.turn("gray", "t2"), (0, ""))
        self.complete("t1")
        self.complete("t2")
        self.assertEqual(self.turn("brooks", "t3"), (0, ""))

    def yubaba_week(self):
        """Yubaba with its week, which every Yubaba model draws too, at
        10% (F1264: ChatGPT Plus's five-hour and week windows)."""
        self.pools(80.0, worker=self.yubaba() + '\n[[pool]]\n'
                   'name = "Yubaba week"\nkind = "weekly"\ntarget = 95\n'
                   'providers = ["yubaba"]\n')
        history = json.loads((self.root / "history.json").read_text())
        history += [reading("Yubaba week", 1, 10.0),
                    reading("Yubaba week", 0, 10.0)]
        (self.root / "history.json").write_text(json.dumps(history),
                                                encoding="utf-8")

    def test_an_exempt_turn_holds_the_windows_drawn_with_its_pool(self):
        # Brooks's turn is exempt for Yubaba, so Gray's is not exempt for
        # Yubaba's week: a worker job draws the two together.
        self.yubaba_week()
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assert_paced(self.turn("gray", "t2"))

    def test_a_window_drawn_with_an_unfed_pool_is_not_exempt_again(self):
        # Brooks's exempt turn for Yubaba fed nothing, so its next turn is
        # not exempt for Yubaba's week either.
        self.yubaba_week()
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.complete("t1")
        self.assert_paced(self.turn("brooks", "t2"))

    def api_credit(self):
        """A worker pool whose one chained model is on the api route."""
        self.pools(80.0, worker='[[pool]]\nname = "API credit"\n'
                   'kind = "session"\nmeter = "availability_mark"\n'
                   'concurrency = 1\nproviders = ["api"]\n')
        (self.root / "chains.toml").write_text(
            '[dcfs-reviewer]\nmodels = ["api/claude-opus-5-5", "seat/m"]\n',
            encoding="utf-8")

    def test_a_pool_whose_route_refuses_every_job_is_not_idle(self):
        # HOME holds no API key file, so the route refuses every run
        # (api_route.refusal) and no worker job could draw the pool.
        self.api_credit()
        with mock.patch.dict(os.environ, {"HOME": str(self.root)}):
            self.assert_paced(self.turn(
                "brooks", "t1",
                "--api-ledger", str(self.root / "credit.jsonl")))

    def test_with_no_home_a_pool_on_the_api_route_is_not_idle(self):
        # With HOME unset the route's ledger and key file have no path
        # (admission.expand), which is no exemption, not no answer.
        self.api_credit()
        with mock.patch.dict(os.environ):
            os.environ.pop("HOME", None)
            self.assert_paced(self.turn("brooks", "t1"))

    def test_a_held_pool_the_turn_draws_holds_the_pools_drawn_with_it(self):
        # yubaba/m draws Yubaba and Shared. Brooks's turn is exempt for
        # Shared, so it holds Yubaba too. Gray's seat model, seat/shared,
        # draws Shared itself, so Gray's turn judges only Yubaba, which
        # Brooks's turn holds.
        self.pools(80.0, worker=self.yubaba() + '\n[[pool]]\n'
                   'name = "Shared"\nkind = "session"\n'
                   'meter = "availability_mark"\nconcurrency = 2\n'
                   'routes = ["yubaba/m", "seat/shared"]\n')
        pathlib.Path(self.states["gray"]).write_text(
            json.dumps({"model": "seat/shared", "backend": "opencode"}),
            encoding="utf-8")
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assertEqual(self.turns()["t1"]["pool"], "Shared")
        self.assert_paced(self.turn("gray", "t2", model="seat/shared"))

    def test_a_pool_drawn_with_an_unfed_pool_the_turn_draws_is_barred(self):
        # yubaba/m draws Yubaba and Shared, as above. Brooks's exempt turn
        # for Shared fed nothing. Its next turn runs on seat/shared, which
        # draws Shared itself, and is still not exempt for Yubaba.
        self.pools(80.0, worker=self.yubaba() + '\n[[pool]]\n'
                   'name = "Shared"\nkind = "session"\n'
                   'meter = "availability_mark"\nconcurrency = 2\n'
                   'routes = ["yubaba/m", "seat/shared"]\n')
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assertEqual(self.turns()["t1"]["pool"], "Shared")
        self.complete("t1")
        pathlib.Path(self.states["brooks"]).write_text(
            json.dumps({"model": "seat/shared", "backend": "opencode"}),
            encoding="utf-8")
        self.assert_paced(self.turn("brooks", "t2", model="seat/shared"))

    def test_exempt_turns_are_at_most_the_pools_slots(self):
        self.pools(80.0, worker=self.yubaba("concurrency = 2\n"))
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assertEqual(self.turn("gray", "t2"), (0, ""))
        self.assert_paced(self.turn("abbe", "t3"))

    def test_a_pool_with_no_concurrency_takes_one_exempt_turn(self):
        self.pools(80.0, worker=self.yubaba(""))
        self.assertEqual(self.turn("brooks", "t1"), (0, ""))
        self.assert_paced(self.turn("gray", "t2"))


# A chain file whose entry draws the Gemini week, so check paces it.
GEMINI_CHAIN = '[dcfs-implementer]\nmodels = ["agy/gemini-x"]\n'


class PaceTest(unittest.TestCase):
    """F976, judged with pacing on (PacingSwitchTest pins the setting): a
    pool with a window of a week or more is paced again, so a job whose
    draw would put the pool ahead of its line to the reset is refused
    (russ, 2026-11-14: "Yes, add back pacing until we have quota planning
    landed. Once that lands we don't need pacing anymore."). The line is
    the pre-F941 one, the target by the share of the period gone; F941's
    ceiling still refuses on its own."""

    def admit(self, used, pool=None, hours_left=48, **job):
        # 48 hours to the reset of a 168-hour week: the line is
        # 95 * 120 / 168 = 67.857.
        pool = pool or weekly("Gemini week")
        resets = (NOW + datetime.timedelta(hours=hours_left)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        history = [reading(pool["name"], 1, used, resets),
                   reading(pool["name"], 0, used, resets)]
        return admission.admit(
            pool, history, dict({"priority": 3}, **job), [], [], NOW)

    def test_tonights_gemini_week_is_refused_ahead_of_its_line(self):
        # Main 458-459: the Gemini week went 66% to 88% in 47 minutes
        # with six days left; its line then is 95 * 24 / 168 = 13.6.
        decision = self.admit(88.0, hours_left=144)
        self.assertFalse(decision.admitted)
        self.assertIn("Gemini week", decision.reason)
        self.assertIn("pace line of 13.6%", decision.reason)
        self.assertIn("pace_week_pools is on", decision.reason)

    def test_one_job_is_admitted_at_the_start_of_a_window(self):
        # Main 630: the ChatGPT Plus week reset to 0.0% and Kleinrock's
        # 3.20-point job was refused against a pace line of 0.0%, which
        # passes 3.20 only after 3.2 * WEEK_HOURS / DEFAULT_TARGET hours.
        # pace_refusal compares the draw with the larger of the pace line
        # and the job's own bound, so one job fits at the reset.
        self.assertTrue(self.admit(0.0, hours_left=168,
                                   cost_bound_points=3.2).admitted)

    def test_a_second_job_at_the_start_waits_for_the_line(self):
        # Points held for another job count against the job's own bound
        # as against the pace line: a second job at the reset waits for
        # the pace line.
        decision = self.admit(0.0, hours_left=168, cost_bound_points=3.2,
                              reserved_points={"Gemini week": 3.2})
        self.assertFalse(decision.admitted)
        self.assertIn("pace line of 3.2%", decision.reason)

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
            [], NOW)
        self.assertTrue(decision.admitted, decision.reason)

    def test_a_week_behind_its_line_admits(self):
        self.assertTrue(self.admit(60.0).admitted)

    def test_the_jobs_draw_is_counted_against_the_line(self):
        self.assertFalse(self.admit(66.0, cost_bound_points=2.0).admitted)
        self.assertTrue(self.admit(66.0, cost_bound_points=1.0).admitted)

    def test_points_held_for_other_jobs_are_counted_too(self):
        decision = self.admit(66.0, reserved_points={"Gemini week": 2.0})
        self.assertFalse(decision.admitted)
        self.assertIn("2.00 reserved", decision.reason)

    def test_the_old_hold_over_pace_key_changes_nothing(self):
        pool = weekly("Gemini week", hold_over_pace=False)
        self.assertFalse(self.admit(69.0, pool=pool).admitted)

    def test_a_five_hour_window_is_not_paced(self):
        pool = {"name": "Gemini five-hour", "kind": "session"}
        self.assertTrue(self.admit(90.0, pool=pool, hours_left=4).admitted)

    def test_a_daily_pool_is_not_paced(self):
        # Half of its day gone, it would be ahead of a line at 47.5.
        pool = {"name": "OpenCode free tier", "kind": "daily",
                "period_hours": 24}
        self.assertTrue(self.admit(60.0, pool=pool, hours_left=12).admitted)

    def test_the_credit_is_not_paced_by_the_window_line(self):
        # F1152: the API credit is a promotional grant, paced from its last
        # reading to its target by its expiry (CreditPaceTest), not by the
        # line from the window's start (47.5 here); its ceiling still binds.
        pool = {"name": "Anthropic API credit", "kind": "monthly",
                "target": 95, "providers": ["api"]}
        self.assertTrue(self.admit(50.0, pool=pool,
                                   hours_left=360).admitted)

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

    def test_the_thursday_ramp_is_not_paced(self):
        # In the ramp's last 24 hours the ceiling is 99 (russ, 2026-10-18,
        # "ramp up spend on Thursday"); the line at 12 hours left is 88.2.
        pool = weekly("Claude week", ramp_hours=24, ramp_target=99)
        self.assertTrue(self.admit(92.0, pool=pool, hours_left=12).admitted)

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

    def test_a_deciding_turn_keeps_the_class_gate(self):
        # Main 898: "877/878 exempt a review on a change's path to landing,
        # not coordinator turns, and free text must never grant an
        # exemption." A turn's --deciding comes from the coordinator's role
        # in the roles table, from wake commands and from message text.
        for kind in ("turn/cold", "turn/warm"):
            with self.subTest(kind=kind):
                self.assertFalse(self.admit(
                    69.0, deciding=True, job_kind=kind, **{"class": 3}
                ).admitted)
                self.assertTrue(self.admit(
                    69.0, deciding=True, job_kind=kind, **{"class": 1}
                ).admitted)

    def test_class_1_alone_does_not_exempt_a_job_from_pacing(self):
        decision = self.admit(69.0, **{"class": 1})
        self.assertFalse(decision.admitted)
        self.assertIn("pace line of 67.9%", decision.reason)

    def test_erlangs_work_is_paced_like_any_other(self):
        # F971 ends F984's exemption (russ, 2026-11-15: "Make sure the
        # exemption is removed once we have quota planning").
        self.assertFalse(self.admit(69.0, coordinator="Erlang").admitted)
        self.assertFalse(self.admit(69.0, coordinator="Lamport").admitted)

    def test_the_ceiling_still_refuses(self):
        decision = self.admit(95.0, deciding=True)
        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_check_refuses_a_job_ahead_of_the_line_as_capacity(self):
        # Exit 1, a capacity refusal: foreman defers the launch.
        argv = ["check", "--pool", "Gemini week", "--priority", "3",
                "--cost-bound-points", "0"]
        resets = (NOW + datetime.timedelta(hours=144)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        with tempfile.TemporaryDirectory() as root:
            pools = os.path.join(root, "pools.toml")
            with open(pools, "w", encoding="utf-8") as f:
                # A chain entry draws it, so it is paced (UnchainedPaceTest).
                f.write('[[pool]]\nname = "Gemini week"\nkind = "weekly"\n'
                        'target = 95\nroutes = ["agy/gemini"]\n')
            chains = os.path.join(root, "chains.toml")
            with open(chains, "w", encoding="utf-8") as f:
                f.write(GEMINI_CHAIN)
            history = os.path.join(root, "history.json")
            with open(history, "w", encoding="utf-8") as f:
                json.dump([reading("Gemini week", 1, 66.0, resets),
                           reading("Gemini week", 0, 88.0, resets)], f)
            err = io.StringIO()
            code = admission.main(
                argv + ["--pools", pools, "--history", history, "--now",
                        "2026-11-04T12:00:00Z", "--chains", chains,
                        "--reservations",
                        os.path.join(root, "reservations.json")],
                io.StringIO(), err)
        self.assertEqual(code, 1)
        self.assertIn("pace line", err.getvalue())


class PacingSwitchTest(unittest.TestCase):
    """One tracked setting switches pacing, and this class pins its
    value; russ turned it back on 2026-11-16 ("Do it. Re-enable
    pacing") and 2026-11-17 ("Once I use the reset I want the
    protections re-enabled"). Pacing is a setting so that it need not
    be built again if it is switched off (russ, relayed in Main 503:
    "let's initially just disable it, with a future date to delete
    it"); docs/rules/process/pace-week-pools-until-planning.md says
    what F985 does on its date. Off, the ceiling and the holds still
    refuse."""

    def admit(self, settings, used=88.0):
        # Tonight's Gemini week (PaceTest): six days left, line at 13.6.
        resets = (NOW + datetime.timedelta(hours=144)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        pool = weekly("Gemini week")
        history = [reading(pool["name"], 0, used, resets)]
        with mock.patch.object(admission, "SETTINGS", settings):
            return admission.admit(pool, history, {"priority": 3}, [], [],
                                   NOW)

    def test_the_tracked_setting_is_on_after_the_token(self):
        # russ, 2026-11-17: "Once I use the reset I want the protections
        # re-enabled" (the weekly reset for Max).
        with open(admission.TRACKED_SETTINGS, "rb") as f:
            self.assertIs(tomllib.load(f)["pace_week_pools"], True)

    def test_pacing_off_refuses_nothing_the_ceiling_admits(self):
        self.assertTrue(self.admit(PACING_OFF).admitted)
        decision = self.admit(PACING_OFF, used=95.0)
        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_pacing_on_paces_as_before(self):
        decision = self.admit(admission.SETTINGS)
        self.assertFalse(decision.admitted)
        self.assertIn("pace line of 13.6%", decision.reason)

    def test_unreadable_settings_pace(self):
        # No answer about the setting is no exemption (as mark_chained).
        with tempfile.TemporaryDirectory() as root:
            for text in (None, "not toml [", "pace_week_pools = 1\n"):
                path = os.path.join(root, "admission.toml")
                if text is not None:
                    with open(path, "w", encoding="utf-8") as f:
                        f.write(text)
                with self.subTest(text=text):
                    self.assertFalse(self.admit(path).admitted)


class UnchainedPaceTest(unittest.TestCase):
    """A pool no model_chains entry draws is not paced until one does
    (russ, 2026-11-15, relayed by Main in Main 463 to Erlang: "for a pool
    like Minimax and Cloudflare which is entirely unused otherwise, he's the
    pacing rule should be that he is free to spend without limit until a
    model becomes part of a chain"). Its
    ceiling and the physical checks still bind. `check` reads the chain file
    each time, so the exemption ends by itself when a screen passes."""

    POOL = ('[[pool]]\nname = "MiniMax week"\nkind = "weekly"\ntarget = 99\n'
            'providers = ["minimax-coding-plan"]\n')
    # Six days to the reset: the line is 99 * 24 / 168 = 14.1.
    RESETS = (NOW + datetime.timedelta(hours=144)).strftime(
        "%Y-%m-%dT%H:%M:%SZ")
    CHAINED = ('[dcfs-implementer]\n'
               'models = ["minimax-coding-plan/MiniMax-M3"]\n')

    def admit(self, used, **pool):
        pool = dict({"name": "MiniMax week", "kind": "weekly", "target": 99,
                     "providers": ["minimax-coding-plan"]}, **pool)
        history = [reading("MiniMax week", 1, used, self.RESETS),
                   reading("MiniMax week", 0, used, self.RESETS)]
        return admission.admit(pool, history, {"priority": 3}, [], [], NOW)

    def test_a_pool_no_chain_entry_draws_is_not_paced(self):
        self.assertTrue(self.admit(60.0, chained=False).admitted)

    def test_a_pool_a_chain_entry_draws_is_paced(self):
        decision = self.admit(60.0, chained=True)
        self.assertFalse(decision.admitted)
        self.assertIn("pace line", decision.reason)

    def test_the_ceiling_still_binds_a_pool_no_chain_draws(self):
        decision = self.admit(99.0, chained=False)
        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_the_chained_pools_are_those_an_entry_draws(self):
        chains = model_chain.parse_chains(
            '[dcfs-implementer]\nmodels = ["ollama-cloud/kimi-k3"]\n'
            'non_deciding = ["agy/gemini-x"]\n', "chains.toml")
        pools = [
            {"name": "Ollama Pro month", "providers": ["ollama-cloud"]},
            {"name": "Gemini week", "routes": ["agy/gemini"]},
            {"name": "MiniMax week", "providers": ["minimax-coding-plan"]}]
        self.assertEqual(admission.chained_pools(chains, pools),
                         {"Ollama Pro month", "Gemini week"})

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

    def test_check_does_not_pace_a_pool_the_chain_file_leaves_out(self):
        # The seed's chains have no MiniMax entry, and this file adds none.
        with tempfile.TemporaryDirectory() as root:
            code, err = self.check("", root)
        self.assertEqual((code, err), (0, ""))

    def test_check_paces_it_once_a_chain_entry_draws_it(self):
        with tempfile.TemporaryDirectory() as root:
            code, err = self.check(self.CHAINED, root)
        self.assertEqual(code, 1)
        self.assertIn("pace line", err)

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
            [], NOW)

    def test_a_second_screen_on_a_pool_no_chain_draws_is_refused(self):
        decision = self.admit_beside([["minimax-coding-plan/MiniMax-M3"]],
                                     chained=False)
        self.assertFalse(decision.admitted)
        self.assertIn("one screen at a time", decision.reason)
        self.assertIn("MiniMax week", decision.reason)

    def test_a_second_screen_is_refused_with_pacing_off(self):
        # Main 514: the one-screen limit is not pacing, and holds whether
        # pacing is on or off; this case switches it off (Hamming,
        # f971a-rules 4).
        with mock.patch.object(admission, "SETTINGS", PACING_OFF):
            self.assertFalse(admission.pacing_on())
            decision = self.admit_beside(
                [["minimax-coding-plan/MiniMax-M3"]], chained=False)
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

    def test_a_screen_not_yet_admitted_holds_no_screen_place(self):
        """formal/admission_one_slot.tla, Limit 1 (F1260).

        A screen's foreman that holds and carries no open reservation,
        not yet admitted or deferring, refuses no other screen."""
        with tempfile.TemporaryDirectory() as root:
            proc = os.path.join(root, "proc")
            self.write_proc(proc, self.SCREEN)
            code, err = self.check("", root, ["--running-from-proc", proc])
        self.assertEqual((code, err), (0, ""))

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

    def test_an_unreadable_chain_file_paces_every_pool(self):
        # No answer about the chains is no exemption: the rule stands.
        with tempfile.TemporaryDirectory() as root:
            code, err = self.check(None, root)
        self.assertEqual(code, 1)
        self.assertIn("cannot read the chain file", err)
        self.assertIn("pace line", err)


class PriorityClassTest(unittest.TestCase):
    """Classes remain fallback priority inputs, never budget allocations."""

    # 48 hours to the reset at 47 used.
    HISTORY = [reading("Claude week", 1, 47.0),
               reading("Claude week", 0, 47.0)]

    def admit(self, **job):
        return admission.admit(
            weekly(), self.HISTORY, dict({"priority": 3}, **job), [], [],
            NOW)

    def test_class_ranks_order_only_an_evidenced_scarcity(self):
        preferred = {"id": "preferred", "pool": "Claude week", "priority": 1,
                     "ready": True, "committed": True, "cost_bound_points": 47,
                     "service_seconds": 1, "expires_at": RESETS}
        for cls, want in ((1, True), (2, False), (3, False)):
            decision = admission.admit(weekly(), self.HISTORY,
                {"priority": 3, "class": cls, "cost_bound_points": 2},
                [], [preferred], NOW)
            self.assertEqual(decision.admitted, want, cls)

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
                [], [], NOW)
            self.assertFalse(decision.admitted, cls)

    def test_a_deciding_job_reserves_its_bound_against_the_ceiling(self):
        history = [reading("Claude week", 1, 94.0),
                   reading("Claude week", 0, 94.0)]
        decision = admission.admit(
            weekly(), history,
            {"priority": 1, "class": 1, "deciding": True,
             "cost_bound_points": 2.0}, [], [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_a_deciding_job_cannot_reuse_reserved_headroom(self):
        history = [reading("Claude week", 0, 92.0)]
        decision = admission.admit(
            weekly(), history,
            {"priority": 1, "class": 1, "deciding": True,
             "cost_bound_points": 2.0,
             "reserved_points": {"Claude week": 2.0}}, [], [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_reserved_points_under_the_ceiling_do_not_refuse(self):
        decision = self.admit(reserved_points={"Claude week": 12.0})

        self.assertTrue(decision.admitted)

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
        self.assertEqual(admission.deferred_launch.launcher_class(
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

    def admit(self, pool=None, history=None, job=None, running=(),
              queued=()):
        job = {"priority": 3, **(job or {})}
        if history is None:
            history = [reading("Claude week", 1, 46.0),
                       reading("Claude week", 0, 47.0)]
        return admission.admit(pool or weekly(), history, job, list(running),
                               list(queued), NOW)

    def test_a_job_under_the_ceiling_starts(self):
        self.assertTrue(self.admit().admitted)

    def test_a_steep_burn_does_not_withhold_fit_work(self):
        history = [reading("Claude week", 1, 40.0),
                   reading("Claude week", 0, 47.0)]

        decision = self.admit(history=history)

        self.assertTrue(decision.admitted)

    def test_no_reading_of_a_pool_with_a_ceiling_refuses(self):
        decision = self.admit(history=[])

        self.assertFalse(decision.admitted)
        self.assertIn("no reading", decision.reason)

    def test_a_reading_older_than_a_day_is_no_answer(self):
        decision = self.admit(history=[reading("Claude week", 30, 10.0)])

        self.assertFalse(decision.admitted)
        self.assertIn("no reading", decision.reason)

    def test_one_fresh_reading_is_enough(self):
        decision = self.admit(history=[reading("Claude week", 0, 47.0)])

        self.assertTrue(decision.admitted)

    def test_queued_priority_without_cost_and_service_is_not_evidence(self):
        decision = self.admit(queued=[{"pool": "Claude week", "priority": 1,
                                       "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertTrue(decision.admitted)

    def test_queue_age_alone_is_not_evidence_for_withholding_capacity(self):
        decision = self.admit(
            job={"priority": 3, "queued_at": "2026-11-04T11:30:00Z"},
            queued=[{"pool": "Claude week", "priority": 3,
                     "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertTrue(decision.admitted)

    def test_a_queued_job_of_another_pool_does_not_block(self):
        decision = self.admit(queued=[{"pool": "Gemini week", "priority": 1,
                                       "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertTrue(decision.admitted)

    def test_a_lower_priority_queued_job_does_not_block(self):
        decision = self.admit(queued=[{"pool": "Claude week", "priority": 5,
                                       "queued_at": "2026-11-04T11:00:00Z"}])

        self.assertTrue(decision.admitted)


class ConcurrencyTest(unittest.TestCase):

    POOL = {"name": "Ollama Pro", "kind": "session", "concurrency": 3,
            "providers": ["ollama-cloud"]}

    def admit(self, running):
        return admission.admit(self.POOL, [], {"priority": 3}, running, [],
                               NOW)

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
            pool, history, {"priority": 3, **job}, [], [], NOW)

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

    def test_a_hot_gemini_week_ahead_of_its_line_is_paced(self):
        # F976: at 26 with 9 of 168 hours gone, the line is 5.1.
        decision = self.admit("agy/gemini-3.8-flash-high", self.HOT)

        self.assertFalse(decision.admitted)
        self.assertIn("pace line", decision.reason)

    def test_a_hot_gemini_week_does_not_refuse_a_claude_job_of_agy(self):
        cold = [reading("agy Claude/GPT week", 1, 2.0, self.RESETS),
                reading("agy Claude/GPT week", 0, 2.0, self.RESETS)]

        self.assertTrue(self.admit("agy/gpt-oss-120b-medium",
                                   self.HOT + cold).admitted)

    def test_a_deciding_review_on_a_hot_pool_is_admitted(self):
        decision = self.admit("agy/gemini-3.8-flash-high", self.HOT,
                              priority=1, deciding=True)

        self.assertTrue(decision.admitted)

    def deciding_on_reserve_pool(self, used, hours_left=168):
        """A deciding review on a pool with russ's reserve: target 99, the
        reserve 10 whole at the start of the week, so the ceiling is 89."""
        pool = {"name": "Claude week", "kind": "weekly", "target": 99,
                "reserve": 10, "providers": ["claude"]}
        resets = (NOW + datetime.timedelta(hours=hours_left)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        history = [reading("Claude week", 1, used - 2.0, resets),
                   reading("Claude week", 0, used, resets)]
        return admission.admit(
            pool, history, {"priority": 1, "deciding": True}, [], [], NOW)

    def test_a_deciding_review_stops_at_the_ceiling(self):
        # 88 of an 89 ceiling: admitted.
        self.assertTrue(self.deciding_on_reserve_pool(88.0).admitted)
        # At the ceiling and above it: refused, the reserve is russ's.
        for used in (89.0, 92.0):
            decision = self.deciding_on_reserve_pool(used)
            self.assertFalse(decision.admitted)
            self.assertIn("ceiling", decision.reason)

    def test_the_ceiling_of_a_deciding_review_follows_the_shrinking_reserve(
            self):
        # Half the week left: ceiling 94, so 90 is admitted.
        self.assertTrue(self.deciding_on_reserve_pool(90.0, 84).admitted)

    def test_an_ordinary_job_at_the_ceiling_is_refused_too(self):
        pool = {"name": "Claude week", "kind": "weekly", "target": 99,
                "reserve": 10, "providers": ["claude"]}
        # 48 hours left: the ceiling is 99 - 10 * 48 / 168 = 96.14.
        history = [reading("Claude week", 0, 96.5)]

        decision = admission.admit(
            pool, history, {"priority": 3}, [], [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("ceiling", decision.reason)

    def test_a_deciding_review_with_no_reading_is_no_answer(self):
        pool = {"name": "Claude week", "kind": "weekly", "target": 99,
                "providers": ["claude"]}

        decision = admission.admit(
            pool, [], {"priority": 1, "deciding": True}, [], [], NOW)

        self.assertFalse(decision.admitted)

    def test_a_deciding_review_still_waits_for_a_concurrency_limit(self):
        pools = [dict(self.POOLS[0], concurrency=1, providers=["agy"])]

        decision = admission.admit(
            pools[0], self.HOT, {"priority": 1, "deciding": True},
            ["agy/gemini-y"], [], NOW)

        self.assertFalse(decision.admitted)
        self.assertIn("concurrency", decision.reason)

    def test_main_paces_a_hot_pool_but_not_a_deciding_review(self):
        with tempfile.TemporaryDirectory() as tmp:
            pools = os.path.join(tmp, "pools.toml")
            history = os.path.join(tmp, "history.json")
            with open(pools, "w", encoding="utf-8") as out:
                out.write('[[pool]]\nname = "Gemini week"\n'
                          'kind = "weekly"\ntarget = 95\n'
                          'routes = ["agy/gemini"]\n')
            with open(history, "w", encoding="utf-8") as out:
                json.dump(self.HOT, out)
            chains = os.path.join(tmp, "chains.toml")
            with open(chains, "w", encoding="utf-8") as out:
                out.write(GEMINI_CHAIN)
            argv = ["check", "--model", "agy/gemini-x", "--priority", "3",
                    "--cost-bound-points", "0", "--chains", chains,
                    "--pools", pools, "--history", history,
                    "--availability", os.path.join(tmp, "marks.json"),
                    "--now", "2026-11-04T12:00:00Z"]
            refused = io.StringIO()
            self.assertEqual(admission.main(argv, io.StringIO(), refused), 1)
            self.assertIn("pace line", refused.getvalue())
            self.assertEqual(admission.main(
                argv + ["--deciding"], io.StringIO(), io.StringIO()), 0)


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

    def test_a_refusing_pool_of_the_model_refuses_the_job(self):
        code, err = self.check("claude-opus-5-5")

        # The week has no reading: no answer.
        self.assertEqual(code, 1)
        self.assertIn("Claude week", err)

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

    def test_a_reading_with_no_reset_time_is_no_ceiling_not_a_crash(self):
        pool = {"name": "P", "kind": "weekly"}
        row = dict(reading("P", 0, 40.0), resets=None)

        reason = admission.budget_refusal(pool, [row], {}, NOW)

        self.assertIn("reset", reason)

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

    def test_a_refused_job_exits_one_and_says_why(self):
        code, _, err = self.run_main(
            "--pool", "Claude week", "--priority", "3",
            "--cost-bound-points", "49")

        self.assertEqual(code, 1)
        self.assertIn("ceiling", err)

    def test_a_malformed_queued_element_is_refused_with_a_reason(self):
        for queued in ('[{"pool": "Claude week"}]', '["x"]', '{"a": 1}',
                       '[{"pool": "Claude week", "priority": "high"}]'):
            with self.subTest(queued=queued):
                code, _, err = self.run_main(
                    "--pool", "Claude week", "--priority", "3",
                    "--queued", queued)

                self.assertEqual(code, admission.NOT_CAPACITY)
                self.assertIn("--queued", err)
                self.assertNotIn("Traceback", err)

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

    def test_a_missing_history_leaves_a_pace_pool_without_a_reading(self):
        with open(self.pools, "a", encoding="utf-8") as f:
            f.write('\n[[pool]]\nname = "Claude week 2"\nkind = "weekly"\n'
                    'providers = ["claude"]\n')
        os.remove(self.history)

        code, _, err = self.run_main("--model", "claude-opus-5-5",
                                     "--priority", "3")

        self.assertEqual(code, 1)
        self.assertIn("no reading", err)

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
        measured = os.path.join(root, "measured.json")
        coverage = os.path.join(root, "coverage.json")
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
            "measure": ["measure", "--sessions", root,
                        "--main-transcripts", root, "--runs", root,
                        "--pools", self.pools, "--history", self.history,
                        "--out", measured,
                        "--coverage-measurements", coverage],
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
                for path in (ledger, measured, coverage):
                    self.assertFalse(os.path.exists(path), path)

    def test_a_reading_naming_no_timezone_is_no_answer_and_refuses(self):
        """A reading whose time names no timezone is no answer."""
        with open(self.history, "w", encoding="utf-8") as f:
            json.dump([dict(reading("Claude week", 0, 47.0),
                            when="2026-11-04T11:00:00")], f)

        code, out, err = self.run_main("--pool", "Claude week",
                                       "--priority", "3")

        self.assertEqual((code, out), (admission.NOT_CAPACITY, ""))
        self.assertIn("no answer", err)
        self.assertNotIn("Traceback", err)

    def test_a_reset_that_is_not_a_time_is_no_answer_and_refuses(self):
        """A reading's `resets` that is there but no time is no answer.

        Only an absent or null `resets` is no reset; a falsy one ("", 0,
        false) is not skipped, though a later reading has a good reset.
        """
        for resets in ("", 0, False):
            with self.subTest(resets=resets):
                with open(self.history, "w", encoding="utf-8") as f:
                    json.dump([reading("Claude week", 1, 46.0, resets),
                               reading("Claude week", 0, 47.0)], f)

                code, out, err = self.run_main("--pool", "Claude week",
                                               "--priority", "3")

                self.assertEqual((code, out), (admission.NOT_CAPACITY, ""))
                self.assertIn("no answer", err)
                self.assertNotIn("Traceback", err)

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

    def test_an_api_job_is_judged_by_the_credit_pool(self):
        self.assertEqual(self.run_main("api/claude-opus-5-5")[0], 0)
        self.rows([reading(POOL, 0, 96.0, NEXT_MONTH)])

        code, _, err = self.run_main("api/claude-opus-5-5")

        self.assertEqual(code, 1)
        self.assertIn("Anthropic API credit", err)
        self.assertIn("ceiling", err)

    def test_an_api_entry_with_an_effort_is_judged_by_the_credit_pool(self):
        # F1152: a chain entry names its effort (api/MODEL#EFFORT); the
        # job is still the credit pool's, and its ceiling binds.
        self.assertEqual(self.run_main("api/claude-opus-5-5#medium")[0], 0)
        self.rows([reading(POOL, 0, 96.0, NEXT_MONTH)])

        code, _, err = self.run_main("api/claude-opus-5-5#medium")

        self.assertEqual(code, 1)
        self.assertIn("ceiling", err)

    def test_a_poisoned_ledger_refuses_every_api_job(self):
        with open(self.ledger + ".poisoned", "w", encoding="utf-8") as f:
            f.write("a reply was lost\n")

        code, _, err = self.run_main("api/claude-opus-5-5")

        self.assertEqual(code, admission.NOT_CAPACITY)
        self.assertIn("poisoned", err)
        self.assertIn("a reply was lost", err)

    def test_the_seed_has_the_credit_pool(self):
        # With no pools file at all, an api/ job is still paced.
        with tempfile.TemporaryDirectory() as home, mock.patch.dict(
                os.environ, {"HOME": home}):
            os.environ.pop("DCFS_POOLS", None)
            self.assertEqual(
                self.run_main("api/claude-opus-5-5", pools=False)[0], 0)
            self.rows([reading(POOL, 0, 96.0, NEXT_MONTH)])
            code, _, err = self.run_main("api/claude-opus-5-5", pools=False)
        self.assertEqual(code, 1)
        self.assertIn("ceiling", err)
        seed = admission.model_chain.load_config(
            admission.model_chain.config_seed("pools.toml"),
            admission.model_chain.config_seed("pools.toml"))["pool"]
        pool, = [p for p in seed if p.get("name") == POOL]
        self.assertEqual((pool["kind"], pool["meter"], pool["reading"],
                          pool["target"], pool["providers"]),
                         ("monthly", "console_balance", POOL, 95, ["api"]))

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


def credit_history(moved_at="2026-11-13T17:25:40Z"):
    """The credit's readings: 70.0% before `moved_at`, 70.2% from it to
    CREDIT_NOW, one reading an hour or so as the dashboard takes them."""
    rows = [{"pool": CREDIT, "when": "2026-11-13T12:38:38Z",
             "used_pct": 70.0, "resets": CREDIT_EXPIRY}]
    when = admission.parse_time(moved_at)
    while when <= CREDIT_NOW:
        rows.append({"pool": CREDIT,
                     "when": when.strftime("%Y-%m-%dT%H:%M:%SZ"),
                     "used_pct": 70.2, "resets": CREDIT_EXPIRY})
        when += datetime.timedelta(minutes=67)
    rows.append({"pool": CREDIT, "when": "2026-11-20T11:50:48Z",
                 "used_pct": 70.2, "resets": CREDIT_EXPIRY})
    return rows


class CreditPaceTest(unittest.TestCase):
    """F1152 (russ, 2026-11-20: "Spend promotional deliberately"): the
    API credit's remainder is paced from the reading at which its meter
    last moved to its target by its expiry, not from the window's start,
    whether the pool is reached by `providers` or by `routes`. A job of a
    few dollars is admitted; one far above the share the time since that
    reading has earned is refused (formal/admission_grant_pace.tla)."""

    FORMS = ({"providers": ["api"]}, {"routes": ["api/"]})

    def admit(self, points, form, history=None, **job):
        pool = dict({"name": CREDIT, "kind": "monthly", "target": 99,
                     "meter": "console_balance"}, **form)
        return admission.admit(
            pool, history or credit_history(),
            dict({"priority": 3, "cost_bound_points": points}, **job),
            [], [], CREDIT_NOW)

    def test_a_job_of_a_few_dollars_is_admitted(self):
        # A week at 70.2% has earned 28.8 x 162.4 / 630.6 = 7.4 points:
        # the line is 77.6, and a $4.00 job is 2 points.
        for form in self.FORMS:
            with self.subTest(form=form):
                decision = self.admit(2.0, form)
                self.assertTrue(decision.admitted, decision.reason)

    def test_a_job_far_above_its_share_is_refused(self):
        # $40.00 is 20 points: 90.2 is under the target of 99, but ahead
        # of the line.
        for form in self.FORMS:
            with self.subTest(form=form):
                decision = self.admit(20.0, form)
                self.assertFalse(decision.admitted)
                self.assertIn("Anthropic API credit", decision.reason)
                self.assertIn("pace line of 77.6%", decision.reason)
                self.assertIn("2026-11-13T17:25:40Z", decision.reason)

    def test_a_reading_after_now_is_ignored(self):
        # A reading of 75.0% dated an hour after CREDIT_NOW moves neither
        # the anchor nor the latest reading: the line stays 77.6 from the
        # reading of 2026-11-13T17:25:40Z, as with no such reading.
        history = credit_history() + [
            {"pool": CREDIT, "when": "2026-11-20T12:50:48Z",
             "used_pct": 75.0, "resets": CREDIT_EXPIRY}]
        for form in self.FORMS:
            with self.subTest(form=form):
                decision = self.admit(2.0, form, history)
                self.assertTrue(decision.admitted, decision.reason)
                decision = self.admit(20.0, form, history)
                self.assertFalse(decision.admitted)
                self.assertIn("pace line of 77.6%", decision.reason)
                self.assertIn("2026-11-13T17:25:40Z", decision.reason)

    def test_points_held_for_other_jobs_are_counted(self):
        for form in self.FORMS:
            with self.subTest(form=form):
                decision = self.admit(
                    2.0, form, reserved_points={CREDIT: 6.0})
                self.assertFalse(decision.admitted)
                self.assertIn("6.00 reserved", decision.reason)

    def test_a_day_after_the_meter_moved_the_days_share_is_earned(self):
        # 28.8 x 24 / 492.2 = 1.40 points: $2.00 fits, $4.00 waits.
        history = credit_history(moved_at="2026-11-19T11:50:48Z")
        for form in self.FORMS:
            with self.subTest(form=form):
                self.assertTrue(self.admit(1.0, form, history).admitted)
                decision = self.admit(2.0, form, history)
                self.assertFalse(decision.admitted)
                self.assertIn("pace line of 71.6%", decision.reason)

    def test_a_deciding_review_of_class_1_is_not_paced(self):
        # As pace_exempt: a deciding review of class 1 (or of no class)
        # gates a landing. formal/MC_admission_grant_pace_class_gate.cfg:
        # CreditClassPasses (no class) and CreditClassHeld (class 2).
        history = credit_history(moved_at="2026-11-20T11:50:48Z")
        for form in self.FORMS:
            with self.subTest(form=form):
                self.assertTrue(self.admit(
                    2.0, form, history, deciding=True).admitted)
                self.assertFalse(self.admit(
                    2.0, form, history, deciding=True, **{"class": 2}
                ).admitted)

    def test_the_week_pools_stopgap_leaves_the_credit_line(self):
        # The stopgap exempts deciding reviews of any class from the week
        # pools' pace line only; the credit's own gate stays class 1. The
        # week pools' gate on the credit is the known bug
        # formal/known_bugs/admission_grant_pace_week_gate.cfg.
        history = credit_history(moved_at="2026-11-20T11:50:48Z")
        for form in self.FORMS:
            for cls in (2, 3):
                with self.subTest(form=form, cls=cls):
                    self.assertFalse(self.admit(
                        2.0, form, history, deciding=True, **{"class": cls}
                    ).admitted)

    def test_a_pool_no_chain_entry_draws_is_not_paced(self):
        # As pace_exempt; the ceiling binds.
        for form in self.FORMS:
            with self.subTest(form=form):
                pool = dict({"name": CREDIT, "kind": "monthly",
                             "target": 99, "chained": False}, **form)
                decision = admission.admit(
                    pool, credit_history(),
                    {"priority": 3, "cost_bound_points": 20.0}, [], [],
                    CREDIT_NOW)
                self.assertTrue(decision.admitted, decision.reason)

    def test_the_pace_switch_of_the_week_pools_does_not_unpace_it(self):
        # pace_week_pools is the week pools' switch (F971, F985); the
        # credit is paced either way.
        with mock.patch.object(admission, "SETTINGS", PACING_OFF):
            for form in self.FORMS:
                with self.subTest(form=form):
                    self.assertFalse(self.admit(20.0, form).admitted)

    def test_no_other_pools_line_moves(self):
        # The same readings on a monthly pool that is not the credit: its
        # line is still the target by the share of its 30 days gone,
        # 99 x (1 - 468.1 / 720) = 34.6.
        pool = {"name": "Ollama Pro month", "kind": "monthly", "target": 99,
                "providers": ["ollama-cloud"]}
        history = [dict(row, pool=pool["name"]) for row in credit_history()]
        decision = admission.admit(
            pool, history, {"priority": 3, "cost_bound_points": 2.0}, [],
            [], CREDIT_NOW)
        self.assertFalse(decision.admitted)
        self.assertIn("pace line of 34.6%", decision.reason)
        self.assertIn("share of its period gone", decision.reason)

    @staticmethod
    def check(root, points):
        """`admission check` of an api/ job of `points` on the files under
        `root`: its exit code and stderr."""
        err = io.StringIO()
        code = admission.main(
            ["check", "--model", "api/claude-opus-5-5#medium",
             "--priority", "3", "--cost-bound-points", str(points),
             "--pools", os.path.join(root, "pools.toml"),
             "--history", os.path.join(root, "history.json"),
             "--chains", os.path.join(root, "chains.toml"),
             "--api-ledger", os.path.join(root, "ledger.jsonl"),
             "--availability", os.path.join(root, "marks.json"),
             "--reservations", os.path.join(root, "reservations.json"),
             "--now", "2026-11-20T11:50:48Z"],
            io.StringIO(), err)
        return code, err.getvalue()

    def test_check_admits_a_few_dollars_with_this_pools_numbers(self):
        # Through `check` (the production path): the chain file draws the
        # pool, as it will once Main adds an api/ entry.
        for form in self.FORMS:
            with (self.subTest(form=form),
                  tempfile.TemporaryDirectory() as root):
                key, value = next(iter(form.items()))
                with open(os.path.join(root, "pools.toml"), "w",
                          encoding="utf-8") as f:
                    f.write('[[pool]]\nname = "%s"\nkind = "monthly"\n'
                            'target = 99\nmeter = "console_balance"\n'
                            '%s = %s\n' % (CREDIT, key, json.dumps(value)))
                with open(os.path.join(root, "history.json"), "w",
                          encoding="utf-8") as f:
                    json.dump(credit_history(), f)
                with open(os.path.join(root, "chains.toml"), "w",
                          encoding="utf-8") as f:
                    f.write('[dcfs-implementer]\n'
                            'models = ["api/claude-opus-5-5#medium"]\n')

                self.assertEqual(self.check(root, 2.0), (0, ""))
                code, err = self.check(root, 20.0)
                self.assertEqual(code, 1)
                self.assertIn("pace line of 77.6%", err)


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

    def measured(self, points):
        return {"version": 1, "samples": [{
            "pool": "Claude week", "job_kind": "job", "points": points,
            "source": "a measured job", "service_seconds": 420.0,
            "observed_at": "2026-11-04T10:00:00+00:00",
            "read_at": "2026-11-04T11:00:00+00:00"}]}

    def view(self, model, used=50, body=None, measurements=None,
             running=()):
        return admission.pick_view(
            model, self.POOLS, [reading("Claude week", 1, used)],
            self.EMPTY if body is None else body, measurements,
            list(running), NOW)

    def test_a_pool_with_room_is_not_refused_and_says_its_window(self):
        view = self.view("max/opus", measurements=self.measured(2.0))
        self.assertEqual(view, {"refused": None, "window_end": RESETS,
                                "service": 420.0})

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

    def test_points_held_by_other_jobs_count_against_the_ceiling(self):
        view = self.view("max/opus", used=90, body=self.HELD)
        self.assertIn("Claude week", view["refused"])
        self.assertIn("10.00 reserved", view["refused"])

    def test_the_measured_bound_of_a_job_counts_against_the_ceiling(self):
        view = self.view("max/opus", used=90,
                         measurements=self.measured(6.0))
        self.assertIn("6.00 job points", view["refused"])

    def test_a_stale_reading_is_no_answer_and_refuses(self):
        view = admission.pick_view(
            "max/opus", self.POOLS, [reading("Claude week", 30, 10)],
            self.EMPTY, None, [], NOW)
        self.assertIn("no reading of Claude week", view["refused"])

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

    def test_the_window_end_after_a_reset_is_the_new_windows(self):
        view, reset = self.new_window(1, 0.5)
        self.assertEqual(view["window_end"], (
            reset + datetime.timedelta(days=7)).strftime("%Y-%m-%dT%H:%M:%SZ"))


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
    claim = {"owner": "outage:" + row, "priority": 1, "outage": row}
    return admission.outage_row({"work_claims": [claim]}, NOW, tools)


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
        self.assertIsNone(admission.row_line("F1500", tools))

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
        self.assertIsNone(admission.row_line("F1500", self.tools))

    def test_a_row_line_is_the_first_line_of_the_row(self):
        self.assertTrue(admission.row_line("F1500", self.tools).startswith(
            "F1500\t"))
        self.assertIsNone(admission.row_line("F1502", self.tools))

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
        self.assertTrue(admission.row_is_open_outage("F1500", self.tools))

    def test_a_row_line_with_more_than_six_columns_is_not_a_row(self):
        # A closed OUTAGE row with a stray tab in its what field has seven
        # columns. Truncating to six could read the empty sixth as open.
        self.rewrite_row("F1501",
                         "F1501\t2026-11-19\tErlang\tOUTAGE: an "
                         "outage\tan outage\t\tdone: abc")
        self.assertFalse(admission.row_is_open_outage("F1501", self.tools))
        self.assertEqual(admission.outage_rows(self.tools),
                         [("F1500", self.OPEN_ROW)])

    def test_row_is_open_outage_rejects_closed_missing_and_non_outage_rows(
            self):
        self.assertFalse(admission.row_is_open_outage("F1501", self.tools))
        self.assertFalse(admission.row_is_open_outage("F1502", self.tools))
        _, tools = outage_fixture.main_repo(
            os.path.join(self.root, "t"), (("F1504", "open"),),
            triggers={"F1504": "merged: abc"})
        self.assertFalse(admission.row_is_open_outage("F1504", tools))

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
        self.assertFalse(admission.row_is_open_outage("F1500", self.tools))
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
    """F998: work for an outage is exempt from the quota burn controls
    (russ, 2026-11-16: "Should outages be quota-burn-rate-exempt? If so,
    then that should be in the tooling."). A live work claim naming an open
    follow-up row exempts the job from the reserve-ramped ceiling (the pool
    itself, 100%, is the limit), planning's displacement, the chain holds and
    pacing; the physical checks and other jobs' reservations still apply."""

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

    def test_only_a_live_claim_on_an_open_row_is_an_outage(self):
        later = (NOW + datetime.timedelta(hours=1)).isoformat()
        earlier = (NOW - datetime.timedelta(hours=1)).isoformat()
        for claims, want in (
                ([self.claim("F995")], "F995"),
                ([self.claim("F995", expires_at=later)], "F995"),
                ([self.claim("F995", expires_at=earlier)], None),
                ([self.claim("F996")], None),
                ([self.claim("F997")], None),
                ([{"owner": "x", "priority": 1}], None),
                ([], None)):
            with self.subTest(claims=claims):
                job = {"work_claims": claims}
                self.assertEqual(
                    admission.outage_row(job, NOW, self.tools), want)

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

    def test_a_coordinator_scoped_claim_is_exempt_only_while_live(self):
        # The scope widens the runs a claim reaches
        # (admission_policy.run_work_claims), not its life: expiry and a
        # closed row still exempt nothing.
        later = (NOW + datetime.timedelta(hours=1)).isoformat()
        earlier = (NOW - datetime.timedelta(hours=1)).isoformat()
        for row, extra, want in (
                ("F995", {}, "F995"),
                ("F995", {"expires_at": later}, "F995"),
                ("F995", {"expires_at": earlier}, None),
                ("F996", {}, None),
                ("F997", {}, None)):
            with self.subTest(row=row, extra=extra):
                claims = [self.claim(row, scope="coordinator", **extra)]
                job = {"work_claims": claims}
                self.assertEqual(
                    admission.outage_row(job, NOW, self.tools), want)

    def admit(self, used, queued=(), outage=None, **extra):
        pool = weekly(reserve=10)
        job = dict({"priority": 3, "cost_bound_points": 2}, **extra)
        if outage:
            job["outage"] = outage
        return admission.admit(pool, [reading(pool["name"], 0, used)], job,
                               [], list(queued), NOW)

    def test_the_ramped_ceiling_gives_way_to_the_pool_itself(self):
        # 48 h left of a week: ceiling 95 - 10 * 48/168 = 92.14.
        self.assertFalse(self.admit(91).admitted)
        decision = self.admit(91, outage="F995")
        self.assertTrue(decision.admitted, decision.reason)
        self.assertIn("F995", decision.reason)
        self.assertFalse(self.admit(99, outage="F995").admitted)
        self.assertFalse(self.admit(
            91, outage="F995", reserved_points={"Claude week": 9}).admitted)

    def test_planned_work_does_not_displace_an_outage(self):
        preferred = {"id": "preferred", "pool": "Claude week", "priority": 1,
                     "ready": True, "committed": True,
                     "cost_bound_points": 71, "service_seconds": 1,
                     "expires_at": RESETS}
        self.assertFalse(self.admit(20, [preferred]).admitted)
        self.assertTrue(self.admit(20, [preferred], outage="F995").admitted)

    def test_pacing_does_not_refuse_an_outage(self):
        # PaceTest's case: 88% six days before the reset is far ahead.
        pool = weekly("Gemini week")
        resets = (NOW + datetime.timedelta(hours=144)).strftime(
            "%Y-%m-%dT%H:%M:%SZ")
        history = [reading(pool["name"], 0, 88.0, resets)]
        job = {"priority": 3, "cost_bound_points": 1}
        self.assertFalse(
            admission.admit(pool, history, job, [], [], NOW).admitted)
        self.assertTrue(admission.admit(
            pool, history, dict(job, outage="F995"), [], [], NOW).admitted)

    def test_concurrency_still_refuses_an_outage(self):
        pool = weekly(concurrency=1, providers=["claude"])
        decision = admission.admit(
            pool, [reading(pool["name"], 0, 10)],
            {"priority": 3, "cost_bound_points": 1, "outage": "F995"},
            ["claude"], [], NOW)
        self.assertFalse(decision.admitted)

    def test_chain_holds_do_not_hold_off_an_outage(self):
        pool = weekly(reserve=10)
        history = [reading(pool["name"], 0, 70)]
        priced = {"cost_bounds": {"Claude week": 2},
                  "reserved_points": {"Claude week": 0}}
        held = {"Claude week": 21}
        holders = {"Claude week": {"someone"}}
        self.assertFalse(admission._headroom_decision(
            pool, history, priced, held, holders, NOW).admitted)
        self.assertTrue(admission._headroom_decision(
            pool, history, dict(priced, outage="F995"), held, holders,
            NOW).admitted)


class PreferredWitnessTest(unittest.TestCase):
    def preferred(self, **extra):
        return dict({"id": "preferred", "pool": "Claude week", "priority": 1,
                     "ready": True, "committed": True,
                     "cost_bound_points": 2, "service_seconds": 1,
                     "expires_at": RESETS}, **extra)

    def refusal(self, queued):
        return admission.admission_policy.scarcity_refusal(
            weekly(), [reading("Claude week", 0, 92)],
            {"id": "mine", "priority": 3, "cost_bound_points": 2},
            queued, NOW, 95)

    def test_incomplete_or_uncommitted_evidence_cannot_refuse(self):
        for change in ({"ready": False}, {"committed": False},
                       {"depends": ["unfinished"]},
                       {"eligible_pools": ["Claude week", "alternative"]},
                       {"service_seconds": None}, {"cost_bound_points": None},
                       {"service_seconds": 1e300},
                       {"expires_at": NOW.isoformat()}):
            with self.subTest(change=change):
                self.assertIsNone(self.refusal([self.preferred(**change)]))

    def test_duplicate_identity_never_creates_extra_quota(self):
        item = self.preferred(cost_bound_points=1)
        self.assertIsNone(self.refusal([item, item]))
        self.assertIsNone(self.refusal([
            self.preferred(), self.preferred(cost_bound_points=1)]))

    def test_individually_feasible_jobs_need_a_joint_service_witness(self):
        expiry = (NOW + datetime.timedelta(seconds=3)).isoformat()
        jobs = [self.preferred(id=name, cost_bound_points=1,
                              service_seconds=2, expires_at=expiry)
                for name in ("first", "second")]
        self.assertIsNone(self.refusal(jobs))
        jobs[1]["service_seconds"] = 1
        self.assertIn('"committed_points": 2', self.refusal(jobs))

    def test_blocked_work_must_fit_between_its_unblocking_and_expiry(self):
        # F971: work blocked until `not_before` is a witness only if its
        # service fits between then and its expiry.
        expiry = (NOW + datetime.timedelta(seconds=3)).isoformat()
        later = (NOW + datetime.timedelta(seconds=2)).isoformat()
        self.assertIsNone(self.refusal([self.preferred(
            service_seconds=2, expires_at=expiry, not_before=later)]))
        why = self.refusal([self.preferred(
            service_seconds=1, expires_at=expiry, not_before=later)])
        self.assertIn('"committed_points": 2', why)
        self.assertIn('"starts_at": "%s"' % (
            NOW + datetime.timedelta(seconds=2)).isoformat(), why)

    def test_expired_and_impossible_claims_do_not_donate_priority(self):
        for expiry, remaining in ((NOW.isoformat(), 0), (RESETS, 1e300)):
            job = {"class": 3, "work_claims": [{"owner": "worker",
                   "priority": 1, "expires_at": expiry,
                   "remaining_service_seconds": remaining}]}
            self.assertEqual(admission.admission_policy.inherited(job, NOW),
                             (3, None, []))


class DependencySupplyTest(unittest.TestCase):
    def pool(self, name, **extra):
        return dict({"name": name, "providers": ["worker"], "target": 10,
                     "window_seconds": 2}, **extra)

    def history(self, name, used=0, seconds=2):
        reset = NOW + datetime.timedelta(seconds=seconds)
        return {"pool": name, "used_pct": used, "when": NOW.isoformat(),
                "resets": reset.isoformat()}

    def supply(self, pools, history, costs, seconds=6, service=1):
        ending = NOW + datetime.timedelta(seconds=seconds)
        return admission.dependencies.joint_supply(
            pools, history, costs, NOW, ending,
            service, stale_after=admission.STALE)

    def test_chain_discovery_keeps_joint_pools_and_shares_models(self):
        role = admission.model_chain.Role(["worker/model"], ["other/model"])
        chains = admission.model_chain.Chains(
            {"author": role, "review": role}, {})
        pools = [self.pool("week"), self.pool("month"),
                 self.pool("other", providers=["other"])]
        routes = admission.dependencies.worker_routes(
            chains, ["author", "review"],
            lambda model: admission.pools_of(model, pools))
        self.assertEqual({row["model"]: row["pools"] for row in routes}, {
            "worker/model": ["month", "week"], "other/model": ["other"]})
        self.assertEqual(routes[0]["roles"], ["author", "review"])

    def test_a_ramping_pool_is_unknown_supply_like_a_reserve_pool(self):
        # Its ceiling moves with the time to its reset (pool_target), so
        # the fixed target is not its supply.
        pools = [self.pool("week", window_seconds=100, ramp_hours=24,
                           ramp_target=12)]
        result = self.supply(pools, [self.history("week", seconds=100)],
                             {"week": 1})
        self.assertIsNone(result["units"])
        self.assertIn("dynamic ceiling", result["reason"])

    def test_a_depleted_codrawn_long_pool_makes_short_supply_unreachable(self):
        pools = [self.pool("short", concurrency=1),
                 self.pool("long", window_seconds=100)]
        result = self.supply(pools, [self.history("short"),
            self.history("long", used=10, seconds=100)],
            {"short": 1, "long": 1}, service=None)
        self.assertEqual(result["units"], 0)

    def test_joint_supply_uses_cost_units_and_independent_reset_clocks(self):
        pools = [self.pool("short", concurrency=1),
                 self.pool("long", window_seconds=4, target=8)]
        result = self.supply(pools, [self.history("short"),
            self.history("long", seconds=4)], {"short": 2, "long": 4})
        self.assertEqual(result["units"], 4)
        # Expand compact batches independently: still check every start, not
        # just the aggregate capacity of the two visible meters.
        actual = []
        for row in result["schedule"]:
            for index in range(row["units"]):
                start = admission.parse_time(row["starts_at"])
                start += datetime.timedelta(
                    seconds=index * row["spacing_seconds"])
                actual.append(start.isoformat())
        self.assertEqual(actual,
            [(NOW + datetime.timedelta(seconds=second)).isoformat()
             for second in (0, 1, 4, 5)])

    def starts(self, result):
        return [(admission.parse_time(row["starts_at"]) + datetime.timedelta(
                    seconds=index // row["slots"] * row["spacing_seconds"]
                    )).isoformat()
                for row in result["schedule"] for index in range(row["units"])]

    def test_a_k_slot_route_starts_k_jobs_per_service_interval(self):
        # Main 397: k x the slot-seconds before the end over the job duration.
        pool = self.pool("local", concurrency=3, window_seconds=100,
                         target=100)
        result = self.supply([pool], [self.history("local", seconds=100)],
                             {"local": 1}, seconds=4, service=2)
        self.assertEqual(result["units"], 6)
        self.assertEqual(self.starts(result), [
            (NOW + datetime.timedelta(seconds=second)).isoformat()
            for second in (0, 0, 0, 2, 2, 2)])

    def test_a_metered_route_is_bound_by_jointly_reachable_quota(self):
        # Main 397: no slot limit, so no duration is needed; the quota that
        # every co-drawn pool still reaches before the end bounds it.
        pools = [self.pool("short", target=2),
                 self.pool("long", window_seconds=100, target=10)]
        rows = [self.history("short"), self.history("long", seconds=100)]
        result = self.supply(pools, rows, {"short": 1, "long": 1},
                             service=None)
        self.assertEqual(result["units"], 6)
        rows[1]["used_pct"] = 7
        self.assertEqual(self.supply(pools, rows, {"short": 1, "long": 1},
                                     service=None)["units"], 3)

    def test_a_route_with_slots_and_quota_takes_the_fewer(self):
        pool = self.pool("local", concurrency=3, window_seconds=100, target=4)
        rows = [self.history("local", seconds=100)]
        self.assertEqual(self.supply([pool], rows, {"local": 1}, seconds=4,
                                     service=2)["units"], 4)
        pool["target"] = 100
        self.assertEqual(self.supply([pool], rows, {"local": 1}, seconds=4,
                                     service=2)["units"], 6)

    def test_slots_with_an_unknown_duration_or_no_bound_stay_unknown(self):
        pool = self.pool("local", concurrency=3, window_seconds=100)
        result = self.supply([pool], [self.history("local", seconds=100)],
                             {"local": 1}, service=None)
        self.assertIsNone(result["units"])
        self.assertIn("service", result["reason"])
        # A zero window with no slot limit retains no budget to bound it.
        result = self.supply([self.pool("free", window_seconds=0)], [],
                             {"free": 1}, service=1)
        self.assertIsNone(result["units"])
        self.assertIn("unbounded", result["reason"])

    def test_zero_window_supply_is_service_capacity_not_infinite_quota(self):
        pool = self.pool("local", window_seconds=0, concurrency=1)
        result = self.supply([pool], [], {"local": 0}, seconds=4)
        self.assertEqual(result["units"], 4)
        result = self.supply([pool], [], {"local": 0}, service=None)
        self.assertIsNone(result["units"])
        self.assertIn("service", result["reason"])

    def test_missing_period_cost_or_meter_is_uncertainty_not_zero_supply(self):
        for pools, rows, costs in (
                ([self.pool("one", concurrency=1, window_seconds=None)],
                 [self.history("one")], {"one": 1}),
                ([self.pool("one", concurrency=1)], [], {"one": 1}),
                ([self.pool("one", concurrency=1)],
                 [self.history("one")], {})):
            with self.subTest(pools=pools, rows=rows, costs=costs):
                self.assertIsNone(self.supply(pools, rows, costs)["units"])

    def test_unrepresentable_service_arithmetic_is_reported_not_a_crash(self):
        pool = self.pool("local", window_seconds=0, concurrency=1)
        result = self.supply([pool], [], {"local": 0}, service=5e-324)
        self.assertIsNone(result["units"])
        self.assertIn("arithmetic", result["reason"])

    def test_zero_window_service_still_requires_a_fit_instantaneous_unit(self):
        pool = self.pool("local", window_seconds=0, concurrency=1)
        self.assertEqual(self.supply([pool], [], {"local": 11})["units"], 0)

    def test_small_joint_supply_cells_match_a_schedule_enumeration(self):
        # Enumerate complete subsets of integer launch instants independently
        # of the production batch algorithm (the reference's launch charging).
        for short in (0, 1, 2):
            for long in (1, 2, 3):
                for used in (0, 1):
                    for service in (1, 2):
                        for horizon in (1, 2, 3, 4):
                            possible = []
                            for mask in range(1 << horizon):
                                starts = [tick for tick in range(horizon)
                                          if mask & (1 << tick)]
                                if any(b - a < service for a, b in
                                       zip(starts, starts[1:])):
                                    continue
                                valid = True
                                windows = ((short, 0), (long, used))
                                for period, initial in windows:
                                    epochs = {}
                                    for tick in starts:
                                        epoch = (tick // period
                                                 if period else tick)
                                        epochs[epoch] = epochs.get(epoch, 0) + 1
                                    valid = valid and all(
                                        count + (initial if epoch == 0
                                                 else 0) <= 1
                                        for epoch, count in epochs.items())
                                if valid:
                                    possible.append(len(starts))
                            pools = [self.pool("short", target=1,
                                concurrency=1, window_seconds=short),
                                self.pool("long", target=1,
                                          window_seconds=long)]
                            rows = [self.history("short", seconds=short),
                                    self.history("long", used=used,
                                                 seconds=long)]
                            result = self.supply(pools, rows, {"short": 1,
                                "long": 1}, seconds=horizon, service=service)
                            self.assertEqual(result["units"], max(possible),
                                (short, long, used, service, horizon, result))


class MainTranscriptTest(unittest.TestCase):
    """Main 400: Main's cost is read from its own session transcripts."""

    def entry(self, ident, seconds, reads, **extra):
        when = NOW + datetime.timedelta(seconds=seconds)
        return dict({"type": "assistant", "isSidechain": False,
                     "timestamp": when.isoformat().replace("+00:00", "Z"),
                     "message": {"id": ident, "usage": {
                         "cache_read_input_tokens": 0, "iterations": [
                             {"cache_read_input_tokens": reads}]}}}, **extra)

    def test_main_reads_count_each_message_once_inside_the_span(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "session.jsonl"
            # A message is written once per content block with one usage.
            lines = [self.entry("m1", -50, 100), self.entry("m1", -50, 100),
                     self.entry("m2", -10, 40), self.entry("old", -500, 7),
                     self.entry("late", 10, 9),
                     {"type": "user", "timestamp": NOW.isoformat()}]
            path.write_text("".join(json.dumps(item) + "\n"
                                    for item in lines) + "not json\n")
            body = admission.funding.read_main(
                directory, NOW - datetime.timedelta(seconds=100), NOW)
            self.assertEqual(body["reads"], 140)
            self.assertEqual(body["messages"], 2)
            self.assertEqual(body["source"], directory)

    def write(self, path, entries, mode="w"):
        with open(path, mode, encoding="utf-8") as stream:
            stream.write("".join(json.dumps(item) + "\n" for item in entries))

    def large(self, path, count=20000):
        """`count` old messages, outside a 100-second span, then two in it:
        Main's transcript reached 1.34 GB (Main 469)."""
        self.write(path, [self.entry("old%d" % index, -100000 + index, 1)
                          for index in range(count)]
                   + [self.entry("m1", -50, 100), self.entry("m2", -10, 40)])

    def read(self, directory, state, now=NOW):
        return admission.funding.read_main(
            directory, now - datetime.timedelta(seconds=100), now,
            state=state)

    def test_an_appended_message_reads_only_the_appended_bytes(self):
        # Main 469: the dashboard re-read Main's whole transcript at every
        # refresh, under the dashboard lock; it must read only what grew.
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "session.jsonl")
            state = os.path.join(directory, "offsets.json")
            self.large(path)
            self.assertEqual(self.read(directory, state)["reads"], 140)
            before = os.path.getsize(path)
            self.write(path, [self.entry("m3", -5, 2)], mode="a")
            body = self.read(directory, state)
            self.assertEqual(body["reads"], 142)
            self.assertEqual(body["messages"], 3)
            self.assertEqual(body["read_bytes"], os.path.getsize(path) - before)

    def test_the_first_read_skips_what_is_before_the_span(self):
        # With no saved offset, only the span's end of the file is parsed.
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "session.jsonl")
            self.large(path)
            body = self.read(directory, os.path.join(directory, "offsets.json"))
            self.assertEqual(body["reads"], 140)
            self.assertLess(body["read_bytes"], os.path.getsize(path) // 100)

    def test_the_saved_offset_holds_no_partial_line(self):
        # A message half written at one read is read whole at the next.
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "session.jsonl")
            state = os.path.join(directory, "offsets.json")
            self.write(path, [self.entry("m1", -50, 100)])
            line = json.dumps(self.entry("m2", -10, 40)) + "\n"
            with open(path, "a", encoding="utf-8") as stream:
                stream.write(line[:20])
            self.assertEqual(self.read(directory, state)["reads"], 100)
            with open(path, "a", encoding="utf-8") as stream:
                stream.write(line[20:])
            self.assertEqual(self.read(directory, state)["reads"], 140)

    def test_a_replaced_transcript_is_read_again_from_the_span_start(self):
        # Hamming, F978 Carbon seat f978b (message 482): a new inode alone,
        # its file no shorter than the saved offset, is a new file. A
        # second link keeps the old inode live, so it is not reused.
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "session.jsonl")
            state = os.path.join(directory, "offsets.json")
            self.large(path, count=50)
            self.assertEqual(self.read(directory, state)["reads"], 140)
            os.link(path, path + ".old")
            os.unlink(path)
            # Longer than the old file, and with none of its messages.
            self.write(path, [self.entry("new%d" % index, -100000 + index, 1)
                              for index in range(80)]
                       + [self.entry("n1", -20, 5)])
            self.assertGreater(os.path.getsize(path),
                               os.path.getsize(path + ".old"))
            body = self.read(directory, state)
            self.assertEqual((body["reads"], body["messages"]), (5, 1))

    def test_a_transcript_cut_short_in_place_is_read_again(self):
        # The same inode, shorter than the saved offset: rewritten in place.
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "session.jsonl")
            state = os.path.join(directory, "offsets.json")
            self.large(path, count=50)
            self.assertEqual(self.read(directory, state)["reads"], 140)
            inode = os.stat(path).st_ino
            self.write(path, [self.entry("n1", -20, 5)])
            self.assertEqual(os.stat(path).st_ino, inode)
            body = self.read(directory, state)
            self.assertEqual((body["reads"], body["messages"]), (5, 1))
            self.assertEqual(body["read_bytes"], os.path.getsize(path))

    def test_messages_leave_the_span_as_it_moves(self):
        # Saved messages are summed by the span of each read, not kept whole;
        # one stamped after `now` is kept for a later read (message 482).
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "session.jsonl")
            state = os.path.join(directory, "offsets.json")
            self.write(path, [self.entry("m1", -50, 100),
                              self.entry("m2", -10, 40),
                              self.entry("m3", 20, 9)])
            self.assertEqual(self.read(directory, state)["reads"], 140)
            later = NOW + datetime.timedelta(seconds=60)
            body = self.read(directory, state, now=later)
            self.assertEqual((body["reads"], body["read_bytes"]), (49, 0))

    def test_an_earlier_span_is_read_again_from_its_start(self):
        # Not from byte 0: the bisection skips what is before the span.
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "session.jsonl")
            state = os.path.join(directory, "offsets.json")
            self.large(path)
            later = NOW + datetime.timedelta(seconds=60)
            self.assertEqual(self.read(directory, state, now=later)["reads"],
                             40)
            body = self.read(directory, state)
            self.assertEqual(body["reads"], 140)
            self.assertLess(body["read_bytes"], os.path.getsize(path) // 100)

    def test_a_line_written_out_of_order_is_still_in_the_span(self):
        # Claude Code's transcripts step back in time: up to 262 s in the
        # ones measured (transcript-inversions.log). A message in the span
        # written before an older line is still found by the bisection.
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "session.jsonl")
            self.write(path, [self.entry("old%d" % index, -100000 + index, 1)
                              for index in range(20000)]
                       + [self.entry("early", -50, 100),
                          self.entry("older", -350, 7),
                          self.entry("m2", -10, 40)])
            body = self.read(directory, os.path.join(directory, "offsets.json"))
            self.assertEqual((body["reads"], body["messages"]), (140, 2))

    def test_an_unreadable_transcript_directory_is_unknown(self):
        with tempfile.TemporaryDirectory() as directory:
            body = admission.funding.read_main(
                os.path.join(directory, "missing"), NOW, NOW)
            self.assertIsNone(body["reads"])
            self.assertIn("missing", body["reason"])


class FundingMeasurementTest(unittest.TestCase):
    def test_deferred_model_whitespace_does_not_split_funding_demand(self):
        model = "opencode-go/kimi-k3"
        with tempfile.TemporaryDirectory() as directory:
            for index, raw in enumerate((model, " " + model + " ", "   ")):
                admission.deferred_launch.defer(
                    directory, ["s", "lane", "--model", raw], directory,
                    [model], "full", [], 123 + index,
                    environ={"DCFS_DISPATCHER_STATE": "/sessions/one"},
                    entry_gone=lambda entry: False)
            with mock.patch.object(admission.tell, "coordinator_name",
                                   return_value="owner"):
                demand, order = admission._chain_demand({
                    "deferred": directory, "efforts": "unused"})
        self.assertEqual(demand, {("owner", model): 2})
        self.assertEqual(order[("owner", model)][1], 123)

    def test_normalized_deferred_demand_finds_measured_worker_cost(self):
        model = "opencode-go/kimi-k3"
        for raw, count in ((" " + model + " ", 1), ("   ", 0)):
            with self.subTest(raw=raw), \
                    tempfile.TemporaryDirectory() as directory:
                admission.deferred_launch.defer(
                    directory, ["s", "lane", "--model", raw], directory,
                    [model], "full", [], 123,
                    environ={"DCFS_DISPATCHER_STATE": "/sessions/one"},
                    entry_gone=lambda entry: False)
                with mock.patch.object(admission.tell, "coordinator_name",
                                       return_value="owner"):
                    demand, _ = admission._chain_demand({
                        "deferred": directory, "efforts": "unused"})
                context = {
                    "tree": {}, "remaining": {}, "pools": [],
                    "ledger": None, "history": [], "now": NOW,
                    "funding": {"samples": [{"model": model,
                        "worker_costs": {"worker": 2},
                        "worker_service_seconds": 6}]}}
                levels = [{"owner": "owner", "points_per_job": {}}]
                with mock.patch.object(admission, "_chain_levels",
                                       return_value=(levels, [NOW])), \
                        mock.patch.object(admission.dependencies,
                                          "joint_supply",
                                          return_value={"units": 10}):
                    bodies = [admission._fund_chain(leaf, name, jobs, context)
                              for (leaf, name), jobs in demand.items()]
                self.assertEqual(len(bodies), count)
                for body in bodies:
                    self.assertEqual(body["model"], model)
                    self.assertEqual(body["uncertain"], [])

    def episode(self, **extra):
        return dict({"id": "turn-1", "owner": "owner", "state": "/sessions/one",
            "pools": ["coordinator"], "reads": 20, "service_seconds": 10,
            "started_at": (NOW - datetime.timedelta(seconds=10)).isoformat(),
            "ended_at": NOW.isoformat(),
            "source": "synthetic stamped turn"}, **extra)

    def worker(self, reads=100, **extra):
        return dict({"parent": "turn-1", "owner": "owner",
            "state": "/sessions/one", "model": "worker/model",
            "pools": ["short", "long"], "reads": reads,
            "service_seconds": 6, "ended_at": NOW.isoformat(),
            "source": "synthetic worker usage " + str(reads)}, **extra)

    def measure(self, episodes, workers, rates=None):
        rates = rates if rates is not None else {
            "coordinator": {"points_per_read": 0.1},
            "short": {"points_per_read": 0.01},
            "long": {"points_per_read": 0.02}}
        return admission.funding.measure(episodes, workers, rates, NOW)

    def test_a_model_less_deferred_role_has_chain_funding_demand(self):
        with tempfile.TemporaryDirectory() as directory:
            admission.deferred_launch.defer(
                directory, ["s", "lane", "--role", "dcfs-protocol",
                            "--", "--model", "prompt.md"],
                directory, ["api/claude-opus-5-5#high"], "full", [], 123,
                environ={"DCFS_DISPATCHER_STATE": "/sessions/one"},
                entry_gone=lambda entry: False)
            with mock.patch.object(admission.tell, "coordinator_name",
                                   return_value="owner"):
                demand, order = admission._chain_demand({
                    "deferred": directory, "efforts": "unused"})
            key = ("owner", "api/claude-opus-5-5#high")
            self.assertEqual(demand, {key: 1})
            self.assertEqual(order[key][1], 123)

    def test_coordinator_cost_is_divided_by_its_joint_worker_spend(self):
        body = self.measure([self.episode()], [self.worker(), self.worker(300)])
        sample, = body["samples"]
        self.assertEqual(sample["coordinator_points_per_unit"],
                         {"coordinator": 1})
        self.assertEqual(sample["worker_costs"], {"short": 2, "long": 4})
        self.assertEqual(sample["points_per_dependent_point"],
                         {"coordinator": {"short": 0.5, "long": 0.25}})
        self.assertEqual(sample["coordinator_seconds_per_unit"], 5)
        self.assertEqual(sample["worker_service_seconds"], 6)
        self.assertEqual(sample["units"], 2)
        self.assertEqual(sample["owner"], "owner")
        self.assertEqual(body["uncertain"], [])

    def test_cross_owner_state_or_turn_usage_cannot_supply_a_denominator(self):
        for change in ({"parent": "other"}, {"owner": "other"},
                       {"state": "/sessions/other"}):
            body = self.measure([self.episode()], [self.worker(**change)])
            self.assertEqual(body["samples"], [])
            self.assertTrue(body["uncertain"])

    def test_mixed_profiles_and_missing_rates_are_reported(self):
        body = self.measure([self.episode()], [self.worker(),
            self.worker(model="other/model")])
        self.assertEqual(body["samples"], [])
        self.assertIn("mixed", body["uncertain"][0]["reason"])
        body = self.measure([self.episode()], [self.worker()], {
            "coordinator": {"points_per_read": 0.1}})
        self.assertEqual(body["samples"], [])
        self.assertIn("rate", body["uncertain"][0]["reason"])

    def test_future_or_unknown_worker_usage_is_not_measurement_evidence(self):
        future = (NOW + datetime.timedelta(seconds=1)).isoformat()
        for change in ({"reads": None}, {"reads": True},
                       {"service_seconds": None}, {"ended_at": future}):
            body = self.measure([self.episode()], [self.worker(**change)])
            self.assertEqual(body["samples"], [])
            self.assertTrue(body["uncertain"])

    def test_partial_worker_evidence_invalidates_the_funding_episode(self):
        body = admission.funding.measure([self.episode()], [self.worker()], {
            "coordinator": {"points_per_read": 0.1},
            "short": {"points_per_read": 0.01},
            "long": {"points_per_read": 0.02}}, NOW, issues=[{
                "episode": "turn-1", "owner": "owner",
                "reason": "one worker output is incomplete"}])
        self.assertEqual(body["samples"], [])
        self.assertTrue(body["uncertain"])

    def test_nonfinite_funding_ratio_is_uncertainty_not_infinity(self):
        body = self.measure([self.episode()], [self.worker()], {
            "coordinator": {"points_per_read": 0.1},
            "short": {"points_per_read": 5e-324},
            "long": {"points_per_read": 0.02}})
        self.assertEqual(body["samples"], [])
        self.assertIn("arithmetic", body["uncertain"][0]["reason"])

    def test_a_turn_end_before_its_last_spend_is_not_a_funding_stamp(self):
        with tempfile.TemporaryDirectory() as directory:
            state = pathlib.Path(directory) / "one.session.json"
            state.write_text(json.dumps({"model": "coord/model"}))
            origin = {"reservation": "turn-1", "coordinator": "owner",
                      "coordinator_state": str(state), "type": "dcfs_turn",
                      "model": "coord/model", "backend": "opencode"}
            events = [dict(origin, event="start", timestamp=int((NOW -
                        datetime.timedelta(seconds=10)).timestamp() * 1000)),
                {"type": "step_finish", "timestamp": int((NOW -
                    datetime.timedelta(seconds=2)).timestamp() * 1000),
                 "part": {"tokens": {"cache": {"read": 20}}}},
                dict(origin, event="end", timestamp=int((NOW -
                    datetime.timedelta(seconds=4)).timestamp() * 1000))]
            pathlib.Path(str(state) + ".turns.jsonl").write_text(
                "".join(json.dumps(event) + "\n" for event in events))
            rows, issues = admission.funding.read_episodes(directory,
                lambda model: [{"name": "coordinator"}],
                NOW - datetime.timedelta(hours=1), NOW)
            self.assertEqual(rows, [])
            self.assertTrue(issues)

    def test_historical_turn_uses_its_stamped_model(self):
        with tempfile.TemporaryDirectory() as directory:
            state = pathlib.Path(directory) / "one.session.json"
            state.write_text(json.dumps({"model": "changed/model"}))
            origin = {"reservation": "turn-1", "coordinator": "owner",
                      "coordinator_state": str(state), "type": "dcfs_turn",
                      "model": "original/model", "backend": "opencode"}
            events = [dict(origin, event="start", timestamp=int((NOW -
                datetime.timedelta(seconds=10)).timestamp() * 1000)),
                {"type": "step_finish", "timestamp": int((NOW -
                    datetime.timedelta(seconds=5)).timestamp() * 1000),
                 "part": {"tokens": {"cache": {"read": 20}}}},
                dict(origin, event="end",
                     timestamp=int(NOW.timestamp() * 1000))]
            pathlib.Path(str(state) + ".turns.jsonl").write_text(
                "".join(json.dumps(event) + "\n" for event in events))
            rows, issues = admission.funding.read_episodes(directory,
                lambda model: [{"name": model}],
                NOW - datetime.timedelta(hours=1), NOW)
            self.assertEqual(issues, [])
            self.assertEqual(rows[0]["pools"], ["original/model"])

    def test_measure_cli_reads_linked_stamped_turns_and_worker_usage(self):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            sessions = root / "sessions"
            sessions.mkdir()
            state = sessions / "foreman-1.session.json"
            state.write_text(json.dumps({"model": "coord/model",
                                         "backend": "opencode"}))
            def event(kind, seconds, **extra):
                return dict({"type": kind, "timestamp": int((NOW +
                    datetime.timedelta(seconds=seconds)).timestamp() * 1000)},
                    **extra)
            origin = {"reservation": "turn-1", "coordinator": "owner",
                      "coordinator_state": str(state), "model": "coord/model",
                      "backend": "opencode"}
            events = [event("dcfs_turn", 0, event="start",
                            origins=[{"sender": "main"}], **origin),
                event("step_finish", 120,
                      part={"tokens": {"cache": {"read": 20}}}),
                event("dcfs_turn", 180, event="end", **origin)]
            pathlib.Path(str(state) + ".turns.jsonl").write_text(
                "".join(json.dumps(item) + "\n" for item in events))
            runs = root / "runs"
            run = runs / "one"
            run.mkdir(parents=True)
            (run / "tokens.json").write_text(json.dumps({
                "coordinator": "owner", "coordinator_turn": "turn-1",
                "coordinator_state": str(state), "sessions": [{
                    "backend": "opencode", "model": "worker/model",
                    "name": "worker", "duration_s": 60,
                    "usage": {"cache_read_tokens": 100}}]}))
            (run / "worker.jsonl").write_text("".join(json.dumps(item) + "\n"
                for item in [event("step_start", 60),
                    event("step_finish", 120,
                          part={"tokens": {"cache": {"read": 100}}})]))
            pools = root / "pools.toml"
            pools.write_text('[[pool]]\nname="coordinator"\n'
                'providers=["coord"]\nkind="weekly"\ntarget=95\n'
                '[[pool]]\nname="short"\nproviders=["worker"]\n'
                'kind="weekly"\ntarget=95\n'
                '[[pool]]\nname="long"\nproviders=["worker"]\n'
                'kind="weekly"\ntarget=95\n'
                '[[pool]]\nname="local"\nproviders=["worker"]\n'
                'window_seconds=0\nconcurrency=1\n')
            history = root / "history.json"
            ending = NOW + datetime.timedelta(seconds=300)
            history.write_text(json.dumps([{"pool": pool,
                "when": when.isoformat(), "used_pct": points,
                "resets": RESETS} for pool, rise in (("coordinator", 2),
                    ("short", 10), ("long", 20))
                for when, points in ((NOW, 0), (ending, rise))]))
            out = root / "measurements.json"
            transcripts = root / "main"
            transcripts.mkdir()
            (transcripts / "main.jsonl").write_text(json.dumps({
                "type": "assistant", "timestamp": NOW.isoformat(),
                "message": {"id": "m1", "usage": {
                    "cache_read_input_tokens": 500}}}) + "\n")
            error = io.StringIO()
            status = admission.main(["measure", "--sessions", str(sessions),
                "--runs", str(runs), "--pools", str(pools),
                "--history", str(history), "--out", str(out),
                "--main-transcripts", str(transcripts),
                "--now", ending.isoformat()], io.StringIO(), error)
            self.assertEqual((status, error.getvalue()), (0, ""))
            body = json.loads(out.read_text())
            sample, = body["funding"]["samples"]
            self.assertEqual(sample["coordinator_points_per_unit"],
                             {"coordinator": 2})
            self.assertEqual(sample["worker_costs"], {
                "short": 10, "long": 20, "local": 0})
            self.assertIsNone(sample["points_per_dependent_point"][
                "coordinator"]["local"])
            # Chain funding (Main 392-393): tokens per dependent job, not
            # points, so a seat move re-prices at admission.
            chain = body["funding"]["chain"]["owner"]
            self.assertEqual((chain["tokens_per_job"], chain["jobs"]), (20, 1))
            # Main 400: Main's transcript reads, over the job its message
            # started through the coordinator's turn.
            chain = body["funding"]["chain"]["main"]
            self.assertEqual((chain["tokens_per_job"], chain["jobs"]), (500, 1))
            # Main 469: where Main's transcripts were read to is saved beside
            # the measurements, so the next refresh reads only what grew.
            offsets = json.loads(
                (root / "main_transcript_offsets.json").read_text())
            self.assertEqual(list(offsets["files"]),
                             [str(transcripts / "main.jsonl")])


def stamp(seconds):
    return int((NOW + datetime.timedelta(seconds=seconds)).timestamp() * 1000)


class TurnLogOffsetTest(unittest.TestCase):
    """F1000: the dashboard refresh holds a lock, and a full read of each
    coordinator's turns.jsonl there is slow, so each log is read from a
    saved offset and inode, as F978 reads Main's transcripts."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = pathlib.Path(temp.name)
        self.sessions = self.root / "sessions"
        self.sessions.mkdir()
        self.cache = str(self.root / "turn_log_offsets")
        self.pools = [{"name": "coordinator", "providers": ["coord"]},
                      {"name": "claude", "providers": ["claude"]}]

    def session(self, number, model, backend):
        state = self.sessions / ("foreman-%d.session.json" % number)
        state.write_text(json.dumps({"model": model, "backend": backend}))
        return state

    def turn(self, state, reservation, start, end, model, backend, middle):
        origin = {"type": "dcfs_turn", "reservation": reservation,
                  "coordinator": "owner", "coordinator_state": str(state),
                  "model": model, "backend": backend}
        return ([dict(origin, event="start", timestamp=stamp(start),
                      origins=[{"sender": "main", "job": "j-" + reservation}])]
                + middle + [dict(origin, event="end", timestamp=stamp(end))])

    def opencode(self, state, reservation, start):
        return self.turn(state, reservation, start, start + 60,
                         "coord/model", "opencode", [
            {"type": "step_start", "timestamp": stamp(start + 1)},
            {"type": "text", "timestamp": stamp(start + 2),
             "part": {"text": "x" * 500}},
            {"type": "step_finish", "timestamp": stamp(start + 30),
             "part": {"text": "y" * 300,
                      "tokens": {"cache": {"read": 20}, "input": 3}}}])

    def claude(self, state, reservation, start):
        return self.turn(state, reservation, start, start + 60,
                         "claude-opus-5-5", "claude", [
            {"type": "assistant", "message": {"content": "z" * 400}},
            {"type": "result", "usage": {"cache_read_input_tokens": 70}}])

    def log(self, state, events, mode="w", tail=""):
        with open(str(state) + ".turns.jsonl", mode, encoding="utf-8") as f:
            f.write("".join(json.dumps(event) + "\n" for event in events)
                    + tail)
        return str(state) + ".turns.jsonl"

    def readers(self, cache):
        since = NOW - admission.MEASURE_SPAN
        return (admission.turn_logs(str(self.sessions), self.pools, NOW,
                                    cache_dir=cache),
                admission.funding.read_episodes(
                    str(self.sessions),
                    lambda model: admission.pools_of(model, self.pools),
                    since, NOW, cache_dir=cache))

    def test_the_readers_give_from_saved_offsets_what_a_full_read_gives(self):
        coord = self.session(1, "coord/model", "opencode")
        claude = self.session(2, "claude-opus-5-5", "claude")
        self.log(coord, self.opencode(coord, "t1", -900) + [[1, 2]],
                 tail="not json\n")
        self.log(claude, self.claude(claude, "t2", -800))
        self.assertEqual(self.readers(self.cache), self.readers(None))
        self.log(coord, self.opencode(coord, "t3", -300), mode="a")
        self.log(claude, self.claude(claude, "t4", -200), mode="a")
        cached = self.readers(self.cache)
        self.assertEqual(cached, self.readers(None))
        self.assertEqual(len(cached[1][0]), 4)

    def test_an_appended_turn_reads_only_the_appended_bytes(self):
        coord = self.session(1, "coord/model", "opencode")
        path = self.log(coord, self.opencode(coord, "t1", -900))
        first = admission.funding.read_turn_log(path, self.cache)
        self.assertEqual(first["read_bytes"], os.path.getsize(path))
        before = os.path.getsize(path)
        self.log(coord, self.opencode(coord, "t2", -300), mode="a")
        body = admission.funding.read_turn_log(path, self.cache)
        self.assertEqual(body["read_bytes"], os.path.getsize(path) - before)
        self.assertEqual(len(body["events"]), 2 * len(first["events"]))

    def test_the_saved_offset_holds_no_partial_line(self):
        coord = self.session(1, "coord/model", "opencode")
        turn = self.opencode(coord, "t1", -900)
        start, end = turn[0], turn[-1]
        whole = json.dumps(start) + "\n"
        path = self.log(coord, [start], tail=json.dumps(end)[:20])
        body = admission.funding.read_turn_log(path, self.cache)
        self.assertEqual(body["read_bytes"], len(whole))
        with open(path, "a", encoding="utf-8") as f:
            f.write(json.dumps(end)[20:] + "\n")
        body = admission.funding.read_turn_log(path, self.cache)
        self.assertEqual([event["event"] for event in body["events"]],
                         ["start", "end"])

    def test_a_replaced_log_is_read_again_from_its_start(self):
        coord = self.session(1, "coord/model", "opencode")
        path = self.log(coord, self.opencode(coord, "t1", -900))
        admission.funding.read_turn_log(path, self.cache)
        fresh = str(self.root / "fresh")
        with open(fresh, "w", encoding="utf-8") as f:
            f.write("".join(json.dumps(event) + "\n" for event in
                            self.opencode(coord, "t2", -300)))
        os.replace(fresh, path)
        body = admission.funding.read_turn_log(path, self.cache)
        self.assertEqual({event.get("reservation") for event in body["events"]},
                         {"t2", None})

    def test_a_log_cut_short_in_place_is_read_again(self):
        coord = self.session(1, "coord/model", "opencode")
        path = self.log(coord, self.opencode(coord, "t1", -900)
                        + self.opencode(coord, "t2", -600))
        admission.funding.read_turn_log(path, self.cache)
        self.log(coord, self.opencode(coord, "t3", -300))
        body = admission.funding.read_turn_log(path, self.cache)
        self.assertEqual({event.get("reservation") for event in body["events"]},
                         {"t3", None})

    def test_a_log_cut_short_while_it_is_read_ends_the_read(self):
        coord = self.session(1, "coord/model", "opencode")
        path = self.log(coord, self.opencode(coord, "t1", -900)
                        + self.opencode(coord, "t2", -600))
        admission.funding.read_turn_log(path, self.cache)
        self.log(coord, self.opencode(coord, "t3", -300), mode="a")
        kept = self.opencode(coord, "t4", -200)

        def fstat_then_cut(fd):
            # F1000: the log is cut short after its size was read.
            info = os.fstat(fd)
            self.log(coord, kept)
            return info

        # A read that does not stop at the file's end never ends; the test
        # timeout is what ends it.
        admission.funding.read_turn_log(path, self.cache, fstat_then_cut)
        self.assertEqual(
            admission.funding.read_turn_log(path, self.cache)["events"],
            admission.funding.read_turn_log(path)["events"])

    def test_a_cache_holding_a_non_object_event_is_not_used(self):
        coord = self.session(1, "coord/model", "opencode")
        path = self.log(coord, self.opencode(coord, "t1", -900))
        os.makedirs(self.cache)
        with open(os.path.join(self.cache, os.path.basename(path) + ".json"),
                  "w", encoding="utf-8") as f:
            json.dump({"inode": os.stat(path).st_ino, "offset": 0,
                       "events": [1]}, f)
        self.assertEqual(admission.funding.read_turn_log(path, self.cache),
                         admission.funding.read_turn_log(path))

    def test_a_step_whose_part_is_not_an_object_keeps_no_part(self):
        self.assertEqual(admission.funding._turn_event(
            {"type": "step_finish", "timestamp": stamp(-30),
             "part": "x" * 300}),
            {"type": "step_finish", "timestamp": stamp(-30), "part": {}})

    def test_measure_keeps_the_turn_log_offsets_beside_its_output(self):
        coord = self.session(1, "coord/model", "opencode")
        path = self.log(coord, self.opencode(coord, "t1", -900))
        pools = self.root / "pools.toml"
        pools.write_text('[[pool]]\nname="coordinator"\n'
                         'providers=["coord"]\nkind="weekly"\ntarget=95\n')
        history = self.root / "history.json"
        history.write_text("[]")
        out = self.root / "dash" / "measurements.json"
        out.parent.mkdir()
        error = io.StringIO()
        status = admission.main([
            "measure", "--sessions", str(self.sessions),
            "--runs", str(self.root / "runs"), "--pools", str(pools),
            "--history", str(history), "--out", str(out),
            "--now", NOW.isoformat()], io.StringIO(), error)
        self.assertEqual((status, error.getvalue()), (0, ""))
        cached = admission.funding.read_turn_log(
            path, str(out.parent / "turn_log_offsets"))
        self.assertEqual(cached["read_bytes"], 0)


if __name__ == "__main__":
    unittest.main()
