# SPDX-License-Identifier: MIT
"""Tests for setup_lane, run against fake repositories (lane_fixture)."""

import io
import json
import os
import unittest

import lane_fixture
from lane_fixture import commit, git, write
import setup_lane


class SetupFixture(lane_fixture.LaneFixture):
    """A lane with its user.bazelrc, and an empty /proc."""

    def setUp(self):
        super().setUp()
        write(os.path.join(self.lane, "user.bazelrc"), "build --jobs=4\n")
        write(os.path.join(self.lane, ".git", "info", "exclude"),
              "user.bazelrc\n")
        self.env.proc_root = os.path.join(self.home, "proc")
        os.makedirs(self.env.proc_root)

    def process(self, pid, cwd, argv=("claude",), parent=1):
        """A fake /proc entry: its working directory, command and parent."""
        directory = os.path.join(self.env.proc_root, str(pid))
        os.makedirs(directory)
        os.symlink(cwd, os.path.join(directory, "cwd"))
        write(os.path.join(directory, "cmdline"), "\0".join(argv) + "\0")
        write(os.path.join(directory, "stat"),
              "%d (a (b) c) S %d 0 0\n" % (pid, parent))


class SetupLaneTest(SetupFixture):

    def setup(self):
        return setup_lane.setup_lane(self.env, "3", "step-2.1")

    def test_checks_out_the_branch_at_the_tip_of_main(self):
        git(self.lane, "checkout", "-q", "-b", "old-work")
        commit(self.lane, "1.2: old work")
        tip = commit(self.main, "1.3: main moved", name="other")

        report = self.setup()

        self.assertEqual(git(self.lane, "rev-parse", "HEAD"), tip)
        self.assertEqual(git(self.lane, "branch", "--show-current"),
                         "step-2.1")
        self.assertIn("step-2.1", report)

    def test_resets_a_branch_of_that_name_that_already_exists(self):
        git(self.lane, "checkout", "-q", "-b", "step-2.1")
        commit(self.lane, "1.2: stale")
        tip = git(self.main, "rev-parse", "HEAD")

        self.setup()

        self.assertEqual(git(self.lane, "rev-parse", "step-2.1"), tip)

    def test_refuses_a_lane_with_uncommitted_changes(self):
        write(os.path.join(self.lane, "file"), "edited\n")
        git(self.lane, "add", "file")

        with self.assertRaisesRegex(setup_lane.Refusal, "uncommitted"):
            self.setup()

        self.assertEqual(git(self.lane, "branch", "--show-current"), "main")

    def test_refuses_a_lane_with_an_untracked_file(self):
        write(os.path.join(self.lane, "fakeroot", "src"), "left over\n")

        with self.assertRaisesRegex(setup_lane.Refusal, "uncommitted"):
            self.setup()

    def test_ignored_files_do_not_make_a_lane_dirty(self):
        self.setup()

    def test_refuses_a_lane_without_user_bazelrc(self):
        os.remove(os.path.join(self.lane, "user.bazelrc"))

        with self.assertRaisesRegex(setup_lane.Refusal, "user.bazelrc"):
            self.setup()

    def test_refuses_a_lane_a_process_works_in(self):
        os.makedirs(os.path.join(self.lane, "dcfs"))
        self.process(200, os.path.join(self.lane, "dcfs"), ("zsh",))

        with self.assertRaisesRegex(setup_lane.Refusal, "pid 200 .*zsh"):
            self.setup()

    def test_refuses_a_lane_the_dashboard_has_an_agent_on(self):
        write(os.path.join(self.dashboard, "running.json"), json.dumps({
            "a1": {"lane": "lane-3", "subagent_type": "dcfs-implementer"},
            "a2": {"lane": "lane-4", "subagent_type": "dcfs-reviewer"},
        }))

        with self.assertRaisesRegex(setup_lane.Refusal, "dcfs-implementer"):
            self.setup()

    def test_other_lanes_agents_are_no_reason(self):
        write(os.path.join(self.dashboard, "running.json"), json.dumps({
            "a2": {"lane": "lane-4", "subagent_type": "dcfs-reviewer"},
        }))
        self.process(200, os.path.join(self.main, "lanes", "lane-4"))

        self.setup()

    def test_the_lanes_bazel_server_is_no_reason(self):
        self.process(300, self.lane, ("bazel(lane-3)", "-Xmx3g"))

        self.setup()

    def test_this_process_and_its_ancestors_are_no_reason(self):
        self.process(os.getpid(), self.lane, ("python3",), parent=400)
        self.process(400, self.lane, ("zsh",), parent=1)

        self.setup()

    def test_refuses_a_lane_that_does_not_exist(self):
        with self.assertRaisesRegex(setup_lane.Refusal, "lane-9"):
            setup_lane.setup_lane(self.env, "9", "step-2.1")


class MainTest(SetupFixture):

    def run_main(self, argv):
        out, err = io.StringIO(), io.StringIO()
        status = setup_lane.main(argv, env=self.env, stdout=out, stderr=err)
        return status, out.getvalue(), err.getvalue()

    def test_a_refusal_prints_its_reason_on_stderr_and_exits_1(self):
        os.remove(os.path.join(self.lane, "user.bazelrc"))

        status, out, err = self.run_main(
            ["--lane", "3", "--branch", "step-2.1"])

        self.assertEqual((status, out), (1, ""))
        self.assertIn("user.bazelrc", err)

    def test_a_setup_prints_the_report_and_exits_0(self):
        status, out, err = self.run_main(
            ["--lane", "3", "--branch", "step-2.1"])

        self.assertEqual((status, err), (0, ""))
        self.assertIn("step-2.1", out)


if __name__ == "__main__":
    unittest.main()
