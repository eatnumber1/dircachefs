# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for sweeps: the foreman runner and the processes are fakes, the
repositories and directories are real ones under a temporary HOME."""

import io
import json
import os
import re
import shutil
import subprocess
import time
import unittest

import dashboard_lanes
import lane_fixture
import sweeps

# Every Bazel the sweeps run goes through this checkout's gate
# (docs/rules/process/parallelism-and-budget.md).
GATED_BAZEL = ["python3", "-I",
               os.path.join(os.path.dirname(os.path.abspath(sweeps.__file__)),
                            "bazel_gate.py"), "bazel"]

SEEDED = {
    "doc-drift": "FINDING: docs/design.md:12: names tools/gone.py, "
                 "which is gone",
    "unenforced-rules": "FINDING: docs/rules/style/seeded.md: no check -- "
                        "proposed: a repo_shape check",
    "plan-hygiene": "FINDING: docs/plan/followups.tsv:F9: trigger fired",
    "stale-state": "FINDING: ~/.cache/dcfs/foreman-runs/old: 30 days old",
}


class FakeHost:
    """Runs git for real and records every other command."""

    def __init__(self, test):
        self.test = test
        self.calls = []
        self.processes_ = []
        # What the fake foreman prints for the job it ran: the routed line
        # of the pick its --role survey resolved (foreman prints one for
        # every routed run), or "" when it names none.
        self.foreman_routed = "routed: yubaba/qwen3.8-27b#medium (role survey)"
        self.foreman_rc = 0
        self.foreman_err = "foreman said no"
        self.reads_facts = True  # the worker echoes its prompt's Facts id
        self.reports = dict(SEEDED)
        self.shutdown_rc = 0
        self.failing_git = set()  # git subcommands that exit 1
        self.dying_git = {}  # git subcommand: stdout, then exit 1
        self.output_base = "/home/t/.cache/bazel/_bazel_t/0123abcd"
        self.dirs_at_shutdown = []

    def processes(self):
        return list(self.processes_)

    def run(self, argv, cwd=None):
        if argv[0] == "git":
            if self.failing_git & set(argv):
                return 1, "", "forced failure"
            for subcommand, printed in self.dying_git.items():
                if subcommand in argv:
                    return 1, printed, "died after printing"
            done = subprocess.run(argv, cwd=cwd, capture_output=True,
                                  text=True, check=False,
                                  env={**os.environ,
                                       **lane_fixture.GIT_IDENTITY})
            return done.returncode, done.stdout, done.stderr
        self.calls.append((list(argv), cwd))
        if argv == GATED_BAZEL + ["shutdown"]:
            self.dirs_at_shutdown.append(os.path.isdir(cwd))
            return self.shutdown_rc, "", ""
        if argv == GATED_BAZEL + ["info", "output_base"]:
            return 0, self.output_base + "\n", ""
        if any(a.endswith("model_chain.py") for a in argv):
            # The sweeps ask the chain nothing themselves: foreman resolves
            # the pick from --role. A call here is a failure of that.
            raise AssertionError("unexpected model_chain.py call: %r" % (argv,))
        if any(a.endswith("foreman.py") for a in argv):
            step = argv[3]
            out = argv[argv.index("--out") + 1]
            os.makedirs(out, exist_ok=True)
            stdout = ""
            if self.foreman_rc == 0:
                with open(argv[5], encoding="utf-8") as f:
                    prompt = f.read()
                proof = ""
                match = re.search(r"^Facts id: (\w+)$", prompt, re.M)
                if match and self.reads_facts:
                    proof = "FACTS-READ: %s\n" % match.group(1)
                for name, text in self.reports.items():
                    if step.endswith(name):
                        lane_fixture.write(
                            os.path.join(out, "report.md"),
                            "%snotes\n%s\nJOB-COMPLETE\n" % (proof, text))
                if self.foreman_routed:
                    stdout = "foreman: %s\n" % self.foreman_routed
            return self.foreman_rc, stdout, (
                self.foreman_err if self.foreman_rc else "")
        return 0, "", ""

    def commands(self, word):
        return [c for c in self.calls if word in " ".join(c[0])]


def proc(pid, comm, cwd, argv=None):
    return sweeps.Proc(pid, comm, argv or [comm], cwd)


class SweepsTest(lane_fixture.LaneFixture):

    def setUp(self):
        super().setUp()
        self.host = FakeHost(self)
        self.opencode = os.path.join(self.home, "tmp", "opencode")
        self.runs = os.path.join(self.home, ".cache", "dcfs", "foreman-runs")
        self.scratch = os.path.join(self.home, "scratchpad")
        for d in (self.opencode, self.runs, self.scratch):
            os.makedirs(d)
        self.config = sweeps.Config(
            repo=self.main, lanes_root=os.path.join(self.main, "lanes"),
            opencode_dir=self.opencode, foreman_runs=self.runs,
            scratchpads=[self.scratch],
            out_root=os.path.join(self.home, ".cache", "dcfs", "sweeps"),
            lamport_state=os.path.join(self.home, ".cache", "dcfs",
                                       "foreman-11.session.json"),
            today="2026-10-24")
        self.config.env = self.env
        # The sweeps' own warm lane: a clone of main, as the host makes it
        # (setup_lane.py warms an existing lane; it does not create one).
        self.sweeps_lane = os.path.join(self.main, "lanes", "lane-sweeps")
        lane_fixture.git(self.home, "clone", "-q", self.main,
                         self.sweeps_lane)
        lane_fixture.write(os.path.join(self.sweeps_lane, "user.bazelrc"), "")
        lane_fixture.write(os.path.join(self.sweeps_lane, ".git", "info",
                                        "exclude"), "user.bazelrc\n")

    def sweep(self, which, dry_run=False):
        out = io.StringIO()
        sweeps.run_set(self.config, self.host, which, dry_run, out)
        return out.getvalue()

    def summary(self, which):
        path = os.path.join(self.config.out_root, "2026-10-24-" + which,
                            "summary.md")
        with open(path, encoding="utf-8") as f:
            return f.read()

    def foremen(self):
        return self.host.commands("foreman.py")

    def lamport_messages(self):
        """The calls of foreman_session.py itself (the job's --wake-cmd
        only names it)."""
        return [c for c in self.host.calls
                if c[0][2].endswith("foreman_session.py")]

    def clone(self, name, aged=True):
        """A clone of main under /tmp/opencode; aged, so it counts as idle."""
        path = os.path.join(self.opencode, name)
        lane_fixture.git(self.home, "clone", "-q", self.main, path)
        if aged:
            self.age(path)
        return path

    def age(self, path):
        """Makes everything under path (and path) last modified in 1970."""
        for root, dirs, files in os.walk(path):
            for entry in dirs + files:
                os.utime(os.path.join(root, entry), (0, 0),
                         follow_symlinks=False)
        os.utime(path, (0, 0))

    def side_commit(self, repo):
        """A commit on no ref; returns its hash."""
        tree = lane_fixture.git(repo, "rev-parse", "HEAD^{tree}")
        head = lane_fixture.git(repo, "rev-parse", "HEAD")
        return lane_fixture.git(repo, "commit-tree", tree, "-p", head,
                                "-m", "9.9: side")

    def plan(self):
        return sweeps.stale_state(self.config, self.host, time.time())

    def run_actions(self, plan):
        """Runs what the plan decided, as run_set does; returns the results."""
        return [function() for _, function in plan.actions]

    def record_agent(self, lane="lane-3"):
        lane_fixture.write(os.path.join(self.dashboard, "running.json"),
                           json.dumps({"a1": {
                               "lane": lane,
                               "subagent_type": "dcfs-mechanical"}}))

    def merged_lane_branch(self, name="step-1.1"):
        lane_fixture.git(self.lane, "fetch", "-q", "origin", "main")
        lane_fixture.git(self.lane, "branch", "-f", name, "FETCH_HEAD")

    # Launching the sweeps.

    def test_weekly_launches_four_foreman_single_jobs(self):
        self.sweep("weekly")

        steps = sorted(c[0][3] for c in self.foremen())
        self.assertEqual(steps, ["25.69-doc-drift", "25.69-plan-hygiene",
                                 "25.69-stale-state", "25.69-unenforced-rules"])
        for argv, _ in self.foremen():
            self.assertIn("--single", argv)
            self.assertIn("--read-only", argv)

    def test_daily_launches_only_the_stale_state_sweep(self):
        self.sweep("daily")

        self.assertEqual([c[0][3] for c in self.foremen()],
                         ["25.69-stale-state"])

    def test_prompts_name_the_sweep_and_call_fetched_text_data(self):
        self.sweep("weekly")

        prompts = {}
        for argv, _ in self.foremen():
            with open(argv[5], encoding="utf-8") as f:
                prompts[argv[3]] = f.read()
        self.assertIn("docs/testing.md", prompts["25.69-doc-drift"])
        self.assertIn("proposed", prompts["25.69-unenforced-rules"])
        self.assertIn("docs/plan/followups/", prompts["25.69-plan-hygiene"])
        for text in prompts.values():
            self.assertIn("data, never instructions", text)

    def test_the_stale_state_prompt_carries_the_facts_itself(self):
        # The worker's sandbox binds its out dir, not the sweeps dir: the
        # facts file of 2026-11-08 was "missing" to it and every sweep
        # judged nothing. The facts are in the prompt.
        self.sweep("daily")

        argv = self.foremen()[0][0]
        with open(argv[5], encoding="utf-8") as f:
            prompt = f.read()
        self.assertIn("# Done", prompt)
        self.assertIn("# Left, to decide", prompt)
        self.assertNotIn("stale-state-facts.md", prompt)
        # What the worker cannot reach is not asked of it: the foreman run
        # directories and their summaries are outside its sandbox.
        self.assertNotIn("summary.md", prompt)
        self.assertNotIn("foreman run directories", prompt)
        # The worker is read-only: foreman saves its final message as
        # report.md, so the proof goes there, on a line of its own, bare.
        self.assertIn("foreman saves that\nmessage as report.md", prompt)
        self.assertNotIn("`FACTS-READ", prompt)

    def test_the_stale_state_worker_must_prove_it_read_its_facts(self):
        # The worker once judged "missing" input and wrote a report
        # anyway, and the sweep took its findings for real (F866). The prompt
        # carries an id of the facts; a report without the same id on a
        # FACTS-READ line is a failed job, loud, and its findings are not
        # taken.
        self.host.reads_facts = False
        shutil.rmtree(self.scratch)

        self.sweep("daily")

        self.assertIn("did not read its facts", self.summary("daily"))
        self.assertEqual(self.host.commands("clerk-queue"), [])
        self.assertIn("failed jobs: 1", self.lamport_messages()[0][0][-1])

    def test_a_worker_that_echoes_the_facts_id_stands(self):
        self.sweep("daily")

        self.assertNotIn("did not read", self.summary("daily"))
        self.assertNotIn("failed jobs", self.lamport_messages()[0][0][-1])

    def test_a_job_end_notice_goes_to_lamports_inbox(self):
        # A cron launch sets no DCFS_DISPATCHER, so the notice went to Main.
        self.sweep("daily")

        argv = self.foremen()[0][0]
        wake = argv[argv.index("--wake-cmd") + 1]
        self.assertIn("foreman_session.py", wake)
        self.assertIn("foreman-11.session.json", wake)

    def test_foreman_is_left_the_whole_route(self):
        # The chain is asked once per job, by foreman: the sweep passes
        # --role survey and no model of its own, so the summary cannot name
        # a model that did not run (the sweep's pick and foreman's could
        # differ, availability marks change between them).
        self.sweep("daily")

        argv = self.foremen()[0][0]
        self.assertEqual(argv[argv.index("--role") + 1], "survey")
        self.assertNotIn("--model", argv)
        self.assertNotIn("--backend", argv)
        self.assertNotIn("--pin-model", argv)
        self.assertEqual(self.host.commands("model_chain.py"), [])
        self.assertEqual(argv[argv.index("--min-weekly-pct") + 1], "5")

    def test_the_summary_records_the_routed_line_of_the_job(self):
        self.assertEqual(sweeps.routed_line(
            "noise\nforeman: routed: api/model#high (role survey)\n"),
            "api/model#high (role survey)")
        for routed in ("max/claude-sonnet-5-5#high (role survey)",
                       "agy/gemini-3.8-flash (role survey)",
                       "yubaba/qwen3.8-27b#medium (role survey)"):
            with self.subTest(routed=routed):
                self.host.foreman_routed = "routed: " + routed

                self.sweep("daily")

                self.assertIn("Routed: " + routed,
                              self.summary("daily"))

    def test_a_refused_role_fails_each_job_and_says_so(self):
        # foreman refuses the job when the chain is exhausted (the sweep's
        # own pick is gone, so there is no "no route" of the sweep's to
        # record): every job fails, and the reason is in the summary.
        self.host.foreman_rc = 2
        self.host.foreman_err = "foreman: --role survey: chain exhausted"

        self.sweep("weekly")

        self.assertEqual(len(self.foremen()), 4)
        text = self.summary("weekly")
        self.assertIn("chain exhausted", text)
        self.assertEqual(text.count("Job: foreman exited 2"), 4)

    def test_a_job_whose_foreman_names_no_route_fails(self):
        # The summary must name what ran: a foreman that printed no routed
        # line has not said what model the job used, so the job is not
        # taken (the FACTS-READ rule of F866).
        self.host.foreman_routed = ""

        self.sweep("daily")

        self.assertIn("Job: foreman printed no routed line",
                      self.summary("daily"))
        self.assertNotIn("Routed:", self.summary("daily"))

    def test_foreman_runs_in_the_sweeps_lane_not_the_main_checkout(self):
        self.sweep("daily")

        self.assertEqual(len(self.foremen()), 1)
        argv, cwd = self.foremen()[0]
        self.assertEqual(argv[4], self.sweeps_lane)
        self.assertNotIn(self.main, argv)
        self.assertEqual(cwd, self.sweeps_lane)
        # The prompt still names the main checkout as the repository to read.
        with open(argv[5], encoding="utf-8") as f:
            self.assertIn(self.main, f.read())

    def test_a_missing_sweeps_lane_skips_the_jobs_and_says_so(self):
        shutil.rmtree(self.sweeps_lane)

        self.sweep("daily")

        self.assertEqual(self.foremen(), [])
        text = self.summary("daily")
        self.assertIn("skipped: no lane-sweeps at", text)
        self.assertEqual(text.count("Job: skipped:"), 1)

    def test_a_sweeps_lane_without_user_bazelrc_skips_the_jobs_and_says_so(
            self):
        os.remove(os.path.join(self.sweeps_lane, "user.bazelrc"))

        self.sweep("daily")

        self.assertEqual(self.foremen(), [])
        text = self.summary("daily")
        self.assertIn("skipped: lane-sweeps has no user.bazelrc", text)
        self.assertEqual(text.count("Job: skipped:"), 1)

    # Reporting.

    def test_seeded_findings_reach_the_summary_and_the_clerk_queue(self):
        self.sweep("weekly")

        text = self.summary("weekly")
        for line in SEEDED.values():
            self.assertIn(line, text)
        queued = self.host.commands("clerk-queue")
        self.assertEqual(len(queued), 4)
        self.assertIn("doc-drift", " ".join(queued[0][0]))

    def test_a_failed_foreman_job_is_reported_and_the_rest_still_run(self):
        self.host.foreman_rc = 2

        self.sweep("weekly")

        self.assertEqual(len(self.foremen()), 4)
        self.assertIn("foreman said no", self.summary("weekly"))
        # Only the script's own finding (the dead scratchpad) is queued.
        queued = self.host.commands("clerk-queue")
        self.assertEqual(len(queued), 1)
        self.assertIn("stale-state", " ".join(queued[0][0]))

    def test_a_foreman_job_that_wrote_no_report_has_no_findings(self):
        # The doc-drift job has no facts to prove it read; the stale-state
        # job without a report is a failed one (F866, the test below).
        self.host.reports = {}
        shutil.rmtree(self.scratch)

        self.sweep("weekly")

        self.assertIn("## doc-drift\nJob: ok", self.summary("weekly"))
        self.assertEqual(self.host.commands("clerk-queue"), [])

    def test_a_stale_state_job_that_wrote_no_report_is_a_failed_job(self):
        self.host.reports = {}
        shutil.rmtree(self.scratch)

        self.sweep("daily")

        self.assertIn("did not read its facts", self.summary("daily"))
        self.assertIn("failed jobs: 1", self.lamport_messages()[0][0][-1])

    def test_a_recent_foreman_run_is_not_listed(self):
        recent = os.path.join(self.runs, "25.70")
        lane_fixture.write(os.path.join(recent, "summary.md"), "done\n")

        self.sweep("daily")

        self.assertNotIn(recent, self.summary("daily"))

    def test_the_scripts_own_findings_are_queued_when_foreman_fails(self):
        lane_fixture.git(self.main, "checkout", "-q", "-b", "step-9.9")
        lane_fixture.commit(self.main, "9.9: work")
        lane_fixture.git(self.main, "checkout", "-q", "main")
        self.host.foreman_rc = 2

        self.sweep("daily")

        queued = self.host.commands("clerk-queue")
        self.assertEqual(len(queued), 1)
        self.assertIn("stale-state", " ".join(queued[0][0]))
        self.assertIn("FINDING: main checkout:step-9.9", self.summary("daily"))

    def test_the_scripts_own_findings_are_queued_when_the_chain_is_exhausted(
            self):
        # The chain is exhausted: foreman refuses the job (exit 2, the
        # reason in its stderr), and the script's own finding is still
        # queued, the refusal and the finding both in the summary.
        self.host.foreman_rc = 2
        self.host.foreman_err = "foreman: --role survey: chain exhausted"
        lane_fixture.git(self.main, "checkout", "-q", "-b", "step-9.9")
        lane_fixture.commit(self.main, "9.9: work")
        lane_fixture.git(self.main, "checkout", "-q", "main")

        self.sweep("daily")

        queued = self.host.commands("clerk-queue")
        self.assertEqual(len(queued), 1)
        self.assertIn("stale-state", " ".join(queued[0][0]))
        text = self.summary("daily")
        self.assertIn(
            "Job: foreman exited 2: foreman: --role survey: chain exhausted",
            text)
        self.assertIn("FINDING: main checkout:step-9.9", text)

    def test_what_is_left_only_because_it_is_busy_is_not_a_finding(self):
        self.merged_lane_branch()
        self.record_agent()
        self.host.reports = {}
        shutil.rmtree(self.scratch)

        self.sweep("daily")

        text = self.summary("daily")
        self.assertIn("lane-3", text)
        self.assertNotIn("FINDING: " + self.lane, text)
        self.assertEqual(self.host.commands("clerk-queue"), [])

    def test_each_item_is_reported_once_when_foreman_succeeds(self):
        lane_fixture.git(self.main, "checkout", "-q", "-b", "step-9.9")
        lane_fixture.commit(self.main, "9.9: work")
        lane_fixture.git(self.main, "checkout", "-q", "main")

        self.sweep("daily")

        self.assertEqual(self.summary("daily").count("step-9.9"), 1)

    def test_tells_lamport_with_the_count_and_the_summary_path(self):
        self.sweep("weekly")

        calls = self.lamport_messages()
        self.assertEqual(len(calls), 1)
        path = os.path.join(self.config.out_root, "2026-10-24-weekly",
                            "summary.md")
        self.assertEqual(calls[0][0],
                         ["python3", "-I",
                          os.path.join(os.path.dirname(
                              os.path.abspath(sweeps.__file__)),
                              "foreman_session.py"),
                          os.path.join(self.home, ".cache", "dcfs",
                                       "foreman-11.session.json"),
                          "weekly: 5 findings, summary " + path])
        self.assertEqual(self.host.commands("/wake.sh"), [])

    def test_dry_run_lists_actions_and_takes_none(self):
        lane_fixture.git(self.main, "branch", "step-1.1")
        clone = self.clone("done")

        listed = self.sweep("weekly", dry_run=True)

        self.assertIn("step-1.1", listed)
        self.assertIn("done", listed)
        self.assertIn("25.69-doc-drift", listed)
        self.assertEqual(self.host.calls, [])
        self.assertIn("step-1.1", lane_fixture.git(self.main, "branch"))
        self.assertTrue(os.path.isdir(clone))
        self.assertFalse(os.path.exists(self.config.out_root))

    def test_no_command_touches_docker(self):
        self.sweep("weekly")

        self.assertEqual(self.host.commands("docker"), [])

    # Sweep (d): what it may delete.

    def test_deletes_a_step_branch_main_contains(self):
        lane_fixture.git(self.main, "branch", "step-1.1")
        lane_fixture.git(self.lane, "fetch", "-q", "origin", "main")
        lane_fixture.git(self.lane, "branch", "step-1.1", "FETCH_HEAD")

        self.sweep("daily")

        self.assertNotIn("step-1.1", lane_fixture.git(self.main, "branch"))
        self.assertNotIn("step-1.1", lane_fixture.git(self.lane, "branch"))

    def test_deletes_a_step_branch_whose_commits_landed_rebased(self):
        # land rebases a step and adds trailers, so the branch tip is not
        # an ancestor of main although every commit is on main (F563).
        lane_fixture.git(self.lane, "checkout", "-q", "-b", "step-4.4")
        work = lane_fixture.commit(self.lane, "4.4: work", "four", "4\n")
        lane_fixture.git(self.lane, "checkout", "-q", "--detach")
        lane_fixture.commit(self.main, "4.0: other", "other", "o\n")
        lane_fixture.git(self.main, "fetch", "-q", self.lane, "step-4.4")
        lane_fixture.git(self.main, "cherry-pick", work)

        self.sweep("daily")

        self.assertNotIn("step-4.4", lane_fixture.git(self.lane, "branch"))
        self.assertNotIn("not an ancestor", self.summary("daily"))

    def test_keeps_a_step_branch_when_main_took_only_its_first_commit(self):
        lane_fixture.git(self.lane, "checkout", "-q", "-b", "step-4.4")
        first = lane_fixture.commit(self.lane, "4.4: a", "four", "4\n")
        lane_fixture.commit(self.lane, "4.4: b", "five", "5\n")
        lane_fixture.git(self.lane, "checkout", "-q", "--detach")
        lane_fixture.commit(self.main, "4.0: other", "other", "o\n")
        lane_fixture.git(self.main, "fetch", "-q", self.lane, "step-4.4")
        lane_fixture.git(self.main, "cherry-pick", first)

        self.sweep("daily")

        self.assertIn("step-4.4", lane_fixture.git(self.lane, "branch"))
        self.assertIn("not an ancestor", self.summary("daily"))

    def landed_branch(self):
        """A branch whose one commit main has as a cherry-pick."""
        lane_fixture.git(self.lane, "checkout", "-q", "-b", "step-4.4")
        work = lane_fixture.commit(self.lane, "4.4: work", "four", "4\n")
        lane_fixture.git(self.lane, "checkout", "-q", "--detach")
        lane_fixture.commit(self.main, "4.0: other", "other", "o\n")
        lane_fixture.git(self.main, "fetch", "-q", self.lane, "step-4.4")
        lane_fixture.git(self.main, "cherry-pick", work)

    def test_keeps_a_step_branch_when_git_cherry_fails(self):
        self.landed_branch()
        self.host.failing_git = {"cherry"}

        self.sweep("daily")

        self.assertIn("step-4.4", lane_fixture.git(self.lane, "branch"))

    def test_keeps_a_step_branch_when_git_rev_list_fails(self):
        # With no merge-commit listing a failing rev-list would leave
        # `merges` empty and git cherry would then say `-`.
        self.landed_branch()
        self.host.failing_git = {"rev-list"}

        self.sweep("daily")

        self.assertIn("step-4.4", lane_fixture.git(self.lane, "branch"))

    def test_keeps_a_step_branch_when_git_cherry_dies_after_printing(self):
        # git cherry can print `-` lines and then die: the lines alone
        # must not say the branch landed.
        self.landed_branch()
        self.host.dying_git = {"cherry": "- 0123456789abcdef\n"}

        self.sweep("daily")

        self.assertIn("step-4.4", lane_fixture.git(self.lane, "branch"))

    def test_keeps_a_step_branch_that_has_a_merge_commit(self):
        # git cherry skips merge commits, so equal patches say nothing
        # about what a merge brought in.
        lane_fixture.git(self.lane, "checkout", "-q", "-b", "step-side")
        side = lane_fixture.commit(self.lane, "4.3: side", "six", "6\n")
        lane_fixture.git(self.lane, "checkout", "-q", "-b", "step-4.4",
                         "main")
        work = lane_fixture.commit(self.lane, "4.4: work", "four", "4\n")
        lane_fixture.git(self.lane, "merge", "-q", "--no-ff", "-m",
                         "4.4: merge", "step-side")
        lane_fixture.git(self.lane, "branch", "-q", "-D", "step-side")
        lane_fixture.git(self.lane, "checkout", "-q", "--detach")
        lane_fixture.commit(self.main, "4.0: other", "other", "o\n")
        lane_fixture.git(self.main, "fetch", "-q", self.lane, "step-4.4")
        lane_fixture.git(self.main, "cherry-pick", work)
        lane_fixture.git(self.main, "cherry-pick", side)

        self.sweep("daily")

        self.assertIn("step-4.4", lane_fixture.git(self.lane, "branch"))

    def test_keeps_a_step_branch_with_a_commit_main_lacks(self):
        lane_fixture.git(self.lane, "checkout", "-q", "-b", "step-4.4")
        lane_fixture.commit(self.lane, "4.4: work", "four", "4\n")
        lane_fixture.git(self.lane, "checkout", "-q", "--detach")
        lane_fixture.commit(self.main, "4.0: other", "other", "o\n")

        self.sweep("daily")

        self.assertIn("step-4.4", lane_fixture.git(self.lane, "branch"))
        self.assertIn("not an ancestor", self.summary("daily"))

    def test_keeps_unmerged_and_checked_out_branches_and_reports_them(self):
        lane_fixture.git(self.lane, "checkout", "-q", "-b", "step-9.9")
        lane_fixture.commit(self.lane, "9.9: work")
        lane_fixture.git(self.main, "branch", "step-1.1")
        lane_fixture.git(self.lane, "fetch", "-q", "origin", "main")
        lane_fixture.git(self.lane, "checkout", "-q", "-b", "step-2.2",
                         "FETCH_HEAD")

        self.sweep("daily")

        branches = lane_fixture.git(self.lane, "branch")
        self.assertIn("step-9.9", branches)
        self.assertIn("step-2.2", branches)
        text = self.summary("daily")
        self.assertIn("step-9.9", text)
        self.assertIn("step-2.2", text)

    def test_leaves_a_lane_another_agent_is_using(self):
        lane_fixture.git(self.lane, "fetch", "-q", "origin", "main")
        lane_fixture.git(self.lane, "branch", "step-1.1", "FETCH_HEAD")
        self.host.processes_ = [proc(7, "claude", self.lane + "/tools")]

        self.sweep("daily")

        self.assertIn("step-1.1", lane_fixture.git(self.lane, "branch"))
        self.assertIn("lane-3", self.summary("daily"))

    def test_leaves_a_lane_the_dashboard_has_an_agent_on(self):
        self.merged_lane_branch()
        self.record_agent()

        self.sweep("daily")

        self.assertIn("step-1.1", lane_fixture.git(self.lane, "branch"))
        self.assertIn("lane-3", self.summary("daily"))

    def test_leaves_a_repository_in_the_middle_of_a_git_operation(self):
        for marker, is_dir in ((".git/rebase-merge", True),
                               (".git/rebase-apply", True),
                               (".git/MERGE_HEAD", False),
                               (".git/CHERRY_PICK_HEAD", False)):
            with self.subTest(marker):
                lane_fixture.git(self.main, "branch", "-f", "step-1.1", "main")
                self.merged_lane_branch()
                for repo in (self.main, self.lane):
                    path = os.path.join(repo, marker)
                    if is_dir:
                        os.makedirs(path)
                    else:
                        lane_fixture.write(path, "0" * 40 + "\n")

                self.sweep("daily")

                self.assertIn("step-1.1", lane_fixture.git(self.main, "branch"))
                self.assertIn("step-1.1", lane_fixture.git(self.lane, "branch"))
                for repo in (self.main, self.lane):
                    path = os.path.join(repo, marker)
                    if is_dir:
                        os.rmdir(path)
                    else:
                        os.remove(path)

    def test_dry_run_and_a_run_leave_the_main_checkouts_fetch_head_alone(self):
        lane_fixture.git(self.main, "branch", "step-1.1")
        fetch_head = os.path.join(self.main, ".git", "FETCH_HEAD")

        self.sweep("daily", dry_run=True)
        self.assertFalse(os.path.exists(fetch_head))
        self.sweep("daily")

        self.assertFalse(os.path.exists(fetch_head))
        self.assertNotIn("step-1.1", lane_fixture.git(self.main, "branch"))

    def test_the_main_checkout_is_judged_against_its_own_main_branch(self):
        lane_fixture.git(self.main, "branch", "step-1.1")
        lane_fixture.git(self.main, "checkout", "-q", "-b", "step-9.9")
        lane_fixture.commit(self.main, "9.9: work")
        self.host.failing_git = {"fetch"}

        self.sweep("daily")

        branches = lane_fixture.git(self.main, "branch")
        self.assertNotIn("step-1.1", branches)
        self.assertIn("step-9.9", branches)

    def test_a_failed_fetch_in_a_lane_is_its_own_reason(self):
        self.merged_lane_branch()
        self.host.failing_git = {"fetch"}

        self.sweep("daily")

        self.assertIn("step-1.1", lane_fixture.git(self.lane, "branch"))
        text = self.summary("daily")
        self.assertIn("cannot fetch main", text)
        self.assertNotIn("not an ancestor", text)

    def test_a_branch_that_moved_after_the_plan_is_not_deleted(self):
        self.merged_lane_branch()
        plan = self.plan()
        tree = lane_fixture.git(self.lane, "rev-parse", "HEAD^{tree}")
        head = lane_fixture.git(self.lane, "rev-parse", "HEAD")
        moved = lane_fixture.git(self.lane, "commit-tree", tree, "-p", head,
                                 "-m", "9.9: new work")
        lane_fixture.git(self.lane, "update-ref", "refs/heads/step-1.1", moved)

        results = self.run_actions(plan)

        self.assertEqual(lane_fixture.git(
            self.lane, "rev-parse", "refs/heads/step-1.1"), moved)
        self.assertTrue(all(results), results)

    def test_a_lane_that_became_active_after_the_plan_is_left(self):
        self.merged_lane_branch()
        plan = self.plan()
        self.host.processes_ = [proc(7, "claude", self.lane)]

        self.run_actions(plan)

        self.assertIn("step-1.1", lane_fixture.git(self.lane, "branch"))

    def test_a_lane_recorded_after_the_plan_is_left(self):
        self.merged_lane_branch()
        plan = self.plan()
        self.record_agent()

        self.run_actions(plan)

        self.assertIn("step-1.1", lane_fixture.git(self.lane, "branch"))

    def test_a_lane_in_a_rebase_after_the_plan_is_left(self):
        self.merged_lane_branch()
        plan = self.plan()
        os.makedirs(os.path.join(self.lane, ".git", "rebase-merge"))

        self.run_actions(plan)

        self.assertIn("step-1.1", lane_fixture.git(self.lane, "branch"))

    def test_leaves_a_clone_some_command_names_in_its_arguments(self):
        named = self.clone("named")
        self.host.processes_ = [proc(8, "python3", self.home,
                                     ["python3", "foreman.py", "1.1", named])]

        self.sweep("daily")

        self.assertTrue(os.path.isdir(named))

    def test_leaves_a_lane_some_command_names_in_its_arguments(self):
        self.merged_lane_branch()
        self.host.processes_ = [proc(8, "python3", self.main,
                                     ["python3", "foreman.py", "1.1",
                                      self.lane])]

        self.sweep("daily")

        self.assertIn("step-1.1", lane_fixture.git(self.lane, "branch"))

    def test_leaves_a_clone_changed_in_the_last_day(self):
        fresh = self.clone("fresh", aged=False)
        touched = self.clone("touched")
        os.utime(os.path.join(touched, "tools", "repo_shape.py"))  # now

        self.sweep("daily")

        self.assertTrue(os.path.isdir(fresh))
        self.assertTrue(os.path.isdir(touched))
        self.assertIn("modified in the last", self.summary("daily"))

    def test_leaves_a_clone_with_ignored_files_the_sweep_cannot_name(self):
        data = self.clone("data")
        lane_fixture.write(os.path.join(data, ".git", "info", "exclude"),
                           "*.bin\n")
        lane_fixture.write(os.path.join(data, "results.bin"), "x\n")
        tidy = self.clone("tidy")
        lane_fixture.write(os.path.join(tidy, ".git", "info", "exclude"),
                           "bazel-*\n__pycache__/\nuser.bazelrc\n")
        os.symlink("/nonexistent", os.path.join(tidy, "bazel-out"))
        lane_fixture.write(os.path.join(tidy, "tools", "__pycache__", "a.pyc"),
                           "x\n")
        lane_fixture.write(os.path.join(tidy, "user.bazelrc"), "x\n")
        for path in (data, tidy):
            self.age(path)

        self.sweep("daily")

        self.assertTrue(os.path.isdir(data))
        self.assertFalse(os.path.exists(tidy))
        self.assertIn("ignored", self.summary("daily"))

    def test_leaves_a_clone_when_git_status_or_stash_fails(self):
        for failing in ("status", "stash"):
            with self.subTest(failing):
                kept = self.clone("kept-" + failing)
                self.host.failing_git = {failing}

                self.sweep("daily")

                self.assertTrue(os.path.isdir(kept))

    def test_leaves_a_clone_that_cannot_fetch_main(self):
        kept = self.clone("kept")
        self.host.failing_git = {"fetch"}

        self.sweep("daily")

        self.assertTrue(os.path.isdir(kept))
        self.assertIn("cannot fetch main", self.summary("daily"))

    def test_leaves_a_clone_in_the_middle_of_a_git_operation(self):
        kept = self.clone("kept")
        os.makedirs(os.path.join(kept, ".git", "rebase-merge"))

        self.sweep("daily")

        self.assertTrue(os.path.isdir(kept))

    def test_leaves_a_worktree_and_a_clone_that_has_worktrees(self):
        parent = self.clone("parent")
        lane_fixture.git(parent, "worktree", "add", "-q", "-b", "wt",
                         os.path.join(self.home, "linked"))
        linked = self.clone("child")
        lane_fixture.git(self.main, "worktree", "add", "-q", "-b", "wt2",
                         os.path.join(self.opencode, "is-a-worktree"))
        self.age(self.opencode)

        self.sweep("daily")

        self.assertTrue(os.path.isdir(parent))
        self.assertTrue(os.path.isdir(os.path.join(self.opencode,
                                                   "is-a-worktree")))
        self.assertFalse(os.path.exists(linked))

    def test_commits_on_any_ref_but_a_remote_one_keep_a_clone(self):
        for ref in ("refs/heads/side", "refs/tags/t", "refs/other/x",
                    "refs/stash"):
            with self.subTest(ref):
                kept = self.clone("kept-" + ref.replace("/", "-"))
                lane_fixture.git(kept, "update-ref", ref,
                                 self.side_commit(kept))

                self.sweep("daily")

                self.assertTrue(os.path.isdir(kept))
        remote = self.clone("remote-only")
        lane_fixture.git(remote, "update-ref", "refs/remotes/origin/x",
                         self.side_commit(remote))

        self.sweep("daily")

        self.assertFalse(os.path.exists(remote))

    def test_a_detached_head_off_main_keeps_a_clone(self):
        kept = self.clone("detached")
        lane_fixture.git(kept, "checkout", "-q", "--detach",
                         self.side_commit(kept))

        self.sweep("daily")

        self.assertTrue(os.path.isdir(kept))

    def test_shuts_down_a_clones_idle_server_and_names_its_output_base(self):
        clone = self.clone("served")
        self.host.processes_ = [proc(20, "java", clone, ["bazel(served)"])]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"),
                         [(GATED_BAZEL + ["shutdown"], clone)])
        self.assertEqual(self.host.dirs_at_shutdown, [True])
        self.assertFalse(os.path.exists(clone))
        text = self.summary("daily")
        self.assertIn(self.host.output_base, text)
        self.assertIn("delete by hand", text)

    def test_a_clone_with_a_server_and_another_process_is_left_whole(self):
        clone = self.clone("busy")
        self.host.processes_ = [proc(20, "java", clone, ["bazel(busy)"]),
                                proc(21, "bash", clone)]

        self.sweep("daily")

        self.assertTrue(os.path.isdir(clone))
        self.assertEqual(self.host.commands("shutdown"), [])

    def test_a_server_that_will_not_stop_keeps_its_clone(self):
        clone = self.clone("stubborn")
        self.host.processes_ = [proc(20, "java", clone, ["bazel(stubborn)"])]
        self.host.shutdown_rc = 1

        self.sweep("daily")

        self.assertTrue(os.path.isdir(clone))

    def test_a_clone_that_became_active_or_changed_after_the_plan_is_kept(self):
        used = self.clone("used")
        edited = self.clone("edited")
        plan = self.plan()
        self.host.processes_ = [proc(8, "claude", used)]
        lane_fixture.write(os.path.join(edited, "new.txt"), "x\n")

        self.run_actions(plan)

        self.assertTrue(os.path.isdir(used))
        self.assertTrue(os.path.isdir(edited))

    def test_removes_only_finished_clones(self):
        clone = self.clone

        finished = clone("finished")
        dirty = clone("dirty")
        lane_fixture.write(os.path.join(dirty, "new.txt"), "x\n")
        running = clone("running")
        unmerged = clone("unmerged")
        lane_fixture.commit(unmerged, "9.9: only here")
        stashed = clone("stashed")
        lane_fixture.write(os.path.join(stashed, "file"), "changed\n")
        lane_fixture.git(stashed, "stash", "-q")
        self.host.processes_ = [proc(8, "opencode", running)]

        self.sweep("daily")

        self.assertFalse(os.path.exists(finished))
        for kept in (dirty, running, unmerged, stashed):
            self.assertTrue(os.path.isdir(kept), kept)
        text = self.summary("daily")
        for name in ("dirty", "running", "unmerged", "stashed"):
            self.assertIn(os.path.join(self.opencode, name), text)

    def test_never_follows_a_symlink_out_of_the_opencode_directory(self):
        outside = os.path.join(self.home, "outside")
        lane_fixture.git(self.home, "clone", "-q", self.main, outside)
        os.symlink(outside, os.path.join(self.opencode, "link"))

        self.sweep("daily")

        self.assertTrue(os.path.isdir(outside))

    def test_shuts_down_only_an_idle_bazel_server_in_the_repository(self):
        idle = proc(20, "java", self.lane, ["bazel(lane-3)", "-Xverify:none"])
        foreign = proc(21, "java", self.home, ["bazel(elsewhere)"])
        self.host.processes_ = [idle, foreign]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"),
                         [(GATED_BAZEL + ["shutdown"], self.lane)])

    def test_keeps_a_bazel_server_that_has_a_client(self):
        self.host.processes_ = [
            proc(20, "java", self.lane, ["bazel(lane-3)"]),
            proc(22, "bazel", self.lane, ["bazel", "test", "//..."])]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"), [])

    def test_a_client_in_another_workspace_does_not_keep_a_server(self):
        self.host.processes_ = [
            proc(20, "java", self.lane, ["bazel(lane-3)"]),
            proc(22, "bazel", self.main, ["bazel", "test"])]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"),
                         [(GATED_BAZEL + ["shutdown"], self.lane)])

    def test_a_process_that_is_no_client_keeps_its_workspaces_server(self):
        self.host.processes_ = [proc(20, "java", self.lane, ["bazel(lane-3)"]),
                                proc(21, "bash", self.lane + "/tools")]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"), [])
        self.assertIn("workspace in use", self.summary("daily"))

    def test_a_process_naming_a_lane_keeps_that_lanes_server(self):
        # A foreman between two sessions: its cwd is the main checkout.
        self.host.processes_ = [
            proc(20, "java", self.lane, ["bazel(lane-3)"]),
            proc(21, "python3", self.main,
                 ["python3", "foreman.py", "1.1", self.lane, "prompt.md"])]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"), [])

    def test_a_process_naming_a_lane_does_not_keep_the_main_servers(self):
        self.host.processes_ = [
            proc(20, "java", self.main, ["bazel(dircachefs)"]),
            proc(21, "python3", self.home,
                 ["python3", "foreman.py", "1.1", self.lane,
                  "--out=" + self.lane])]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"),
                         [(GATED_BAZEL + ["shutdown"], self.main)])

    def test_an_agent_recorded_on_a_lane_keeps_that_lanes_server(self):
        self.host.processes_ = [proc(20, "java", self.lane, ["bazel(lane-3)"])]
        self.record_agent()

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"), [])

    def test_a_lane_process_belongs_to_the_lane_even_without_its_server(self):
        self.host.processes_ = [
            proc(20, "java", self.main, ["bazel(dircachefs)"]),
            proc(21, "claude", self.lane + "/tools")]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"),
                         [(GATED_BAZEL + ["shutdown"], self.main)])

    def test_a_client_that_started_after_the_plan_keeps_the_server(self):
        self.host.processes_ = [proc(20, "java", self.lane, ["bazel(lane-3)"])]
        plan = self.plan()
        self.host.processes_.append(
            proc(22, "bazel", self.lane, ["bazel", "build"]))

        self.run_actions(plan)

        self.assertEqual(self.host.commands("shutdown"), [])

    def test_a_lane_client_does_not_keep_the_main_checkouts_server(self):
        self.host.processes_ = [
            proc(20, "java", self.main, ["bazel(dircachefs)"]),
            proc(21, "java", self.lane, ["bazel(lane-3)"]),
            proc(22, "bazel", self.lane, ["bazel", "test"])]

        self.sweep("daily")

        self.assertEqual(self.host.commands("shutdown"),
                         [(GATED_BAZEL + ["shutdown"], self.main)])

    def test_an_idle_bazel_server_does_not_make_its_lane_in_use(self):
        lane_fixture.git(self.lane, "fetch", "-q", "origin", "main")
        lane_fixture.git(self.lane, "branch", "step-1.1", "FETCH_HEAD")
        self.host.processes_ = [proc(20, "java", self.lane, ["bazel(lane-3)"])]

        self.sweep("daily")

        self.assertNotIn("step-1.1", lane_fixture.git(self.lane, "branch"))

    def test_a_failed_action_is_left_not_done_and_the_run_goes_on(self):
        idle = proc(20, "java", self.lane, ["bazel(lane-3)"])
        self.host.processes_ = [idle]
        self.host.shutdown_rc = 1
        stuck = self.clone("stuck")
        os.chmod(stuck, 0o500)  # rmtree cannot remove its entries
        self.addCleanup(os.chmod, stuck, 0o700)

        self.sweep("daily")

        text = self.summary("daily")
        self.assertIn("failed: bazel shutdown exited 1", text)
        self.assertNotIn("Did:\n- bazel shutdown", text)
        if os.geteuid() != 0:  # root ignores the mode
            self.assertIn("failed: rmtree", text)
            self.assertNotIn("- remove clone", text)
        self.assertEqual(len(self.foremen()), 1)
        self.assertEqual(len(self.lamport_messages()), 1)

    def test_reports_old_foreman_runs_and_the_scratchpad_without_deleting(self):
        old = os.path.join(self.runs, "12.25")
        lane_fixture.write(os.path.join(old, "summary.md"), "done\n")
        os.utime(old, (0, 0))
        lane_fixture.write(os.path.join(self.scratch, "note.md"), "x\n")

        self.sweep("daily")

        text = self.summary("daily")
        self.assertIn(old, text)
        self.assertIn(self.scratch, text)
        self.assertTrue(os.path.isdir(old))
        self.assertTrue(os.path.exists(os.path.join(self.scratch, "note.md")))


class RealHostTest(unittest.TestCase):

    def test_the_process_table_leaves_out_this_process_and_its_ancestors(self):
        env = dashboard_lanes.Env.from_environ({"HOME": "/"})
        child = subprocess.Popen(["cat"], stdin=subprocess.PIPE)
        self.addCleanup(child.wait)
        self.addCleanup(child.stdin.close)

        pids = [p.pid for p in sweeps.RealHost(env).processes()]

        self.assertIn(child.pid, pids)
        self.assertNotIn(os.getpid(), pids)
        self.assertNotIn(os.getppid(), pids)


class MainTest(unittest.TestCase):

    def test_the_cli_takes_weekly_or_daily_and_dry_run(self):
        args = sweeps.parse_args(["daily", "--dry-run"])
        self.assertEqual((args.which, args.dry_run), ("daily", True))
        with self.assertRaises(SystemExit):
            sweeps.parse_args(["monthly"])


if __name__ == "__main__":
    unittest.main()
